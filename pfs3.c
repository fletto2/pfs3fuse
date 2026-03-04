/*
 * PFS3 Filesystem Core Implementation
 *
 * Read/write implementation for Linux.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/stat.h>
#include <sys/ioctl.h>
#include <linux/fs.h>
#include <time.h>

#include "pfs3.h"

/* Debug macro */
#ifdef DEBUG
#define DPRINTF(fmt, ...) fprintf(stderr, "PFS3: " fmt "\n", ##__VA_ARGS__)
#else
#define DPRINTF(fmt, ...)
#endif

/* Cache size */
#define CACHE_MAX_BLOCKS 256

/*
 * Amiga epoch: Jan 1, 1978 00:00:00 UTC
 * Unix epoch: Jan 1, 1970 00:00:00 UTC
 * Difference: 2922 days
 */
#define AMIGA_EPOCH_OFFSET (2922LL * 24 * 60 * 60)

time_t pfs3_amiga_to_unix_time(uint16_t days, uint16_t mins, uint16_t ticks)
{
    time_t t = (time_t)days * 24 * 60 * 60;
    t += (time_t)mins * 60;
    t += (time_t)ticks / 50;
    t += AMIGA_EPOCH_OFFSET;
    return t;
}

void pfs3_unix_to_amiga_time(time_t t, uint16_t *days, uint16_t *mins, uint16_t *ticks)
{
    t -= AMIGA_EPOCH_OFFSET;
    if (t < 0) t = 0;

    *days = t / (24 * 60 * 60);
    t %= (24 * 60 * 60);
    *mins = t / 60;
    t %= 60;
    *ticks = t * 50;
}

/*
 * Read raw bytes from disk
 */
static int pfs3_read_raw(struct pfs3_volume *vol, uint64_t offset, void *buf, size_t size)
{
    ssize_t ret;

    if (lseek(vol->fd, offset, SEEK_SET) < 0) {
        return -errno;
    }

    ret = read(vol->fd, buf, size);
    if (ret < 0) {
        return -errno;
    }
    if ((size_t)ret != size) {
        return -EIO;
    }

    return 0;
}

/*
 * Write raw bytes to disk
 */
static int pfs3_write_raw(struct pfs3_volume *vol, uint64_t offset, const void *buf, size_t size)
{
    ssize_t ret;

    if (vol->readonly) {
        return -EROFS;
    }

    if (lseek(vol->fd, offset, SEEK_SET) < 0) {
        return -errno;
    }

    ret = write(vol->fd, buf, size);
    if (ret < 0) {
        return -errno;
    }
    if ((size_t)ret != size) {
        return -EIO;
    }

    return 0;
}

/*
 * Read a logical block
 */
int pfs3_read_block(struct pfs3_volume *vol, uint32_t blocknr, void *buf, uint32_t size)
{
    uint64_t offset = vol->partition_start + (uint64_t)blocknr * vol->block_size;
    return pfs3_read_raw(vol, offset, buf, size);
}

/*
 * Write a logical block
 */
int pfs3_write_block(struct pfs3_volume *vol, uint32_t blocknr, const void *buf, uint32_t size)
{
    uint64_t offset = vol->partition_start + (uint64_t)blocknr * vol->block_size;
    DPRINTF("write_block: blocknr=%u offset=0x%lx size=%u", blocknr, offset, size);
    return pfs3_write_raw(vol, offset, buf, size);
}

/*
 * Read a reserved block
 */
int pfs3_read_reserved_block(struct pfs3_volume *vol, uint32_t blocknr, void *buf)
{
    return pfs3_read_block(vol, blocknr, buf, vol->reserved_blksize);
}

/*
 * Write a reserved block
 */
int pfs3_write_reserved_block(struct pfs3_volume *vol, uint32_t blocknr, const void *buf)
{
    return pfs3_write_block(vol, blocknr, buf, vol->reserved_blksize);
}

/*
 * Block cache operations
 */
static struct pfs3_cached_block *cache_find(struct pfs3_volume *vol, uint32_t blocknr)
{
    for (struct pfs3_cached_block *blk = vol->cache_head; blk; blk = blk->next) {
        if (blk->blocknr == blocknr) {
            return blk;
        }
    }
    return NULL;
}

static void cache_remove(struct pfs3_volume *vol, struct pfs3_cached_block *blk)
{
    if (blk->prev) {
        blk->prev->next = blk->next;
    } else {
        vol->cache_head = blk->next;
    }
    if (blk->next) {
        blk->next->prev = blk->prev;
    } else {
        vol->cache_tail = blk->prev;
    }
    vol->cache_count--;
}

static void cache_add_front(struct pfs3_volume *vol, struct pfs3_cached_block *blk)
{
    blk->prev = NULL;
    blk->next = vol->cache_head;
    if (vol->cache_head) {
        vol->cache_head->prev = blk;
    }
    vol->cache_head = blk;
    if (!vol->cache_tail) {
        vol->cache_tail = blk;
    }
    vol->cache_count++;
}

static void cache_move_front(struct pfs3_volume *vol, struct pfs3_cached_block *blk)
{
    if (blk == vol->cache_head) {
        return;
    }
    cache_remove(vol, blk);
    cache_add_front(vol, blk);
}

static int cache_flush_block(struct pfs3_volume *vol, struct pfs3_cached_block *blk)
{
    if (!blk->dirty) {
        return 0;
    }

    int ret;
    /* Data area blocks use block_size, reserved area uses reserved_blksize */
    if (blk->blocknr > vol->last_reserved) {
        ret = pfs3_write_block(vol, blk->blocknr, blk->data, vol->block_size);
    } else {
        ret = pfs3_write_reserved_block(vol, blk->blocknr, blk->data);
    }
    if (ret == 0) {
        blk->dirty = false;
    }
    return ret;
}

static struct pfs3_cached_block *cache_evict(struct pfs3_volume *vol)
{
    /* Find oldest non-locked block */
    for (struct pfs3_cached_block *blk = vol->cache_tail; blk; blk = blk->prev) {
        if (!blk->locked) {
            if (blk->dirty) {
                cache_flush_block(vol, blk);
            }
            cache_remove(vol, blk);
            return blk;
        }
    }
    return NULL;
}

struct pfs3_cached_block *pfs3_get_block(struct pfs3_volume *vol, uint32_t blocknr,
                                          enum pfs3_block_type type)
{
    /* Check cache */
    struct pfs3_cached_block *blk = cache_find(vol, blocknr);
    if (blk) {
        cache_move_front(vol, blk);
        blk->locked = true;
        return blk;
    }

    /* Need to load block */
    if (vol->cache_count >= vol->cache_max) {
        blk = cache_evict(vol);
        if (!blk) {
            return NULL;
        }
    } else {
        blk = calloc(1, sizeof(struct pfs3_cached_block));
        if (!blk) {
            return NULL;
        }
        blk->data = malloc(vol->reserved_blksize);
        if (!blk->data) {
            free(blk);
            return NULL;
        }
    }

    /* Read block */
    if (pfs3_read_reserved_block(vol, blocknr, blk->data) != 0) {
        free(blk->data);
        free(blk);
        return NULL;
    }

    blk->blocknr = blocknr;
    blk->oldblocknr = blocknr;
    blk->type = type;
    blk->dirty = false;
    blk->locked = true;

    cache_add_front(vol, blk);
    return blk;
}

void pfs3_mark_dirty(struct pfs3_volume *vol, struct pfs3_cached_block *blk)
{
    if (!blk->dirty && !vol->readonly) {
        blk->dirty = true;
        vol->dirty = true;
    }
}

void pfs3_release_block(struct pfs3_cached_block *blk)
{
    if (blk) {
        blk->locked = false;
    }
}

int pfs3_flush_cache(struct pfs3_volume *vol)
{
    int ret = 0;
    for (struct pfs3_cached_block *blk = vol->cache_head; blk; blk = blk->next) {
        if (blk->dirty) {
            int r = cache_flush_block(vol, blk);
            if (r != 0 && ret == 0) {
                ret = r;
            }
        }
    }
    return ret;
}

/*
 * Reserved block allocation
 */
uint32_t pfs3_alloc_reserved_block(struct pfs3_volume *vol)
{
    if (vol->readonly) {
        return 0;
    }

    struct pfs3_rootblock *rb = (struct pfs3_rootblock *)vol->rootblock_data;
    uint32_t *bitmap = (uint32_t *)(vol->rootblock_data + vol->reserved_blksize);

    if (vol->alloc.reserved_free == 0) {
        return 0;
    }

    uint32_t num_longs = (vol->num_reserved + 31) / 32;
    uint32_t start = vol->alloc.res_roving / 32;
    uint32_t bit = 31 - (vol->alloc.res_roving % 32);

    DPRINTF("Reserved alloc: num_reserved=%u num_longs=%u start=%u bit=%u first_res=%u res_cluster=%u",
            vol->num_reserved, num_longs, start, bit, vol->first_reserved, vol->res_cluster);

    for (uint32_t i = start; i < num_longs; i++, bit = 31) {
        uint32_t field = pfs3_be32(bitmap[i]);
        DPRINTF("  bitmap[%u] = 0x%08x", i, field);
        if (field == 0) continue;

        for (int j = bit; j >= 0; j--) {
            if (field & (1U << j)) {
                uint32_t blocknr = vol->first_reserved + (i * 32 + (31 - j)) * vol->res_cluster;
                DPRINTF("  Found free at i=%u j=%d -> blocknr=%u", i, j, blocknr);
                if (blocknr <= vol->last_reserved) {
                    /* Mark as allocated */
                    field &= ~(1U << j);
                    bitmap[i] = pfs3_be32(field);
                    vol->alloc.reserved_free--;
                    vol->alloc.res_roving = i * 32 + (31 - j);
                    rb->reserved_free = pfs3_be32(vol->alloc.reserved_free);
                    vol->dirty = true;
                    DPRINTF("Allocated reserved block %u", blocknr);
                    return blocknr;
                }
            }
        }
    }

    /* Wrap around */
    if (vol->alloc.res_roving > 0) {
        vol->alloc.res_roving = 0;
        return pfs3_alloc_reserved_block(vol);
    }

    return 0;
}

void pfs3_free_reserved_block(struct pfs3_volume *vol, uint32_t blocknr)
{
    if (vol->readonly || blocknr == 0 || blocknr > vol->last_reserved) {
        return;
    }

    /* Add to reserved-to-be-freed cache */
    if (vol->alloc.rtbf_index >= vol->alloc.rtbf_size) {
        uint32_t new_size = vol->alloc.rtbf_size ? vol->alloc.rtbf_size * 2 : RTBF_CACHE_SIZE;
        uint32_t *new_buf = realloc(vol->alloc.reserved_tobefreed, new_size * sizeof(uint32_t));
        if (!new_buf) {
            return;
        }
        vol->alloc.reserved_tobefreed = new_buf;
        vol->alloc.rtbf_size = new_size;
    }

    vol->alloc.reserved_tobefreed[vol->alloc.rtbf_index++] = blocknr;
    vol->dirty = true;
}

static void commit_reserved_tobefreed(struct pfs3_volume *vol)
{
    if (vol->alloc.rtbf_index == 0) {
        return;
    }

    struct pfs3_rootblock *rb = (struct pfs3_rootblock *)vol->rootblock_data;
    uint32_t *bitmap = (uint32_t *)(vol->rootblock_data + vol->reserved_blksize);

    for (uint32_t i = 0; i < vol->alloc.rtbf_index; i++) {
        uint32_t blocknr = vol->alloc.reserved_tobefreed[i];
        uint32_t t = (blocknr - vol->first_reserved) / vol->res_cluster;
        uint32_t field = pfs3_be32(bitmap[t / 32]);
        field |= (0x80000000U >> (t % 32));
        bitmap[t / 32] = pfs3_be32(field);
        vol->alloc.reserved_free++;
    }

    rb->reserved_free = pfs3_be32(vol->alloc.reserved_free);
    vol->alloc.rtbf_index = 0;
}

/*
 * Data block allocation from bitmap
 */
static uint32_t alloc_data_block(struct pfs3_volume *vol)
{
    DPRINTF("alloc_data_block: blocks_free=%u longs_per_bmb=%u num_bitmap_blocks=%u bitmap_start=%u",
            vol->alloc.blocks_free, vol->longs_per_bmb, vol->alloc.num_bitmap_blocks,
            vol->alloc.bitmap_start);

    if (vol->readonly || vol->alloc.blocks_free == 0) {
        DPRINTF("alloc_data_block: no free blocks or readonly");
        return 0;
    }

    uint32_t bmseqnr = vol->alloc.roving_ptr / vol->longs_per_bmb;
    uint32_t bmoffset = vol->alloc.roving_ptr % vol->longs_per_bmb;
    uint32_t bit = vol->alloc.rovingbit;

    DPRINTF("alloc_data_block: bmseqnr=%u bmoffset=%u bit=%u", bmseqnr, bmoffset, bit);

    for (uint32_t round = 0; round <= vol->alloc.num_bitmap_blocks; round++) {
        /* Get bitmap block */
        uint32_t bm_blocknr = 0;

        /* Get bitmap index */
        uint32_t bmi_seqnr = bmseqnr / vol->indexes_per_block;
        uint32_t bmi_offset = bmseqnr % vol->indexes_per_block;

        uint32_t bmi_blocknr = pfs3_get_bitmap_index(vol, bmi_seqnr);
        DPRINTF("alloc_data_block: bmi_seqnr=%u bmi_offset=%u bmi_blocknr=%u", bmi_seqnr, bmi_offset, bmi_blocknr);
        if (!bmi_blocknr) {
            bmseqnr = (bmseqnr + 1) % vol->alloc.num_bitmap_blocks;
            bmoffset = 0;
            bit = 0;
            continue;
        }

        struct pfs3_cached_block *bmi_blk = pfs3_get_block(vol, bmi_blocknr, BLK_BMINDEX);
        if (!bmi_blk) {
            bmseqnr = (bmseqnr + 1) % vol->alloc.num_bitmap_blocks;
            bmoffset = 0;
            bit = 0;
            continue;
        }

        uint32_t *bmi_indexes = (uint32_t *)(bmi_blk->data + sizeof(struct pfs3_indexblock));
        bm_blocknr = pfs3_be32(bmi_indexes[bmi_offset]);
        pfs3_release_block(bmi_blk);

        if (!bm_blocknr) {
            bmseqnr = (bmseqnr + 1) % vol->alloc.num_bitmap_blocks;
            bmoffset = 0;
            bit = 0;
            continue;
        }

        struct pfs3_cached_block *bm_blk = pfs3_get_block(vol, bm_blocknr, BLK_BITMAP);
        if (!bm_blk) {
            bmseqnr = (bmseqnr + 1) % vol->alloc.num_bitmap_blocks;
            bmoffset = 0;
            bit = 0;
            continue;
        }

        uint32_t *bitmap = (uint32_t *)(bm_blk->data + sizeof(struct pfs3_bitmapblock));

        /* Scan bitmap */
        for (; bmoffset < vol->longs_per_bmb; bmoffset++, bit = 0) {
            uint32_t field = pfs3_be32(bitmap[bmoffset]);
            if (field == 0) continue;

            for (uint32_t j = 1U << (31 - bit); bit < 32; bit++, j >>= 1) {
                if (field & j) {
                    uint32_t blocknr = (bmseqnr * vol->longs_per_bmb + bmoffset) * 32 + bit +
                                       vol->alloc.bitmap_start;

                    if (blocknr >= vol->num_blocks) {
                        continue;
                    }

                    /* Allocate */
                    field &= ~j;
                    bitmap[bmoffset] = pfs3_be32(field);
                    pfs3_mark_dirty(vol, bm_blk);
                    pfs3_release_block(bm_blk);

                    vol->alloc.blocks_free--;
                    vol->alloc.roving_ptr = bmseqnr * vol->longs_per_bmb + bmoffset;
                    vol->alloc.rovingbit = bit;

                    DPRINTF("Allocated data block %u", blocknr);
                    return blocknr;
                }
            }
        }

        pfs3_release_block(bm_blk);
        bmseqnr = (bmseqnr + 1) % vol->alloc.num_bitmap_blocks;
        bmoffset = 0;
        bit = 0;
    }

    return 0;
}

static void free_data_block(struct pfs3_volume *vol, uint32_t blocknr)
{
    if (vol->readonly || blocknr < vol->alloc.bitmap_start) {
        return;
    }

    /* Add to to-be-freed cache */
    if (vol->alloc.tobefreed_index >= TBF_CACHE_SIZE) {
        /* Cache full - need to commit */
        pfs3_update_freelist(vol);
    }

    vol->alloc.tobefreed[vol->alloc.tobefreed_index][0] = blocknr;
    vol->alloc.tobefreed[vol->alloc.tobefreed_index][1] = 1;
    vol->alloc.tobefreed_index++;
    vol->alloc.blocks_free++;
    vol->dirty = true;
}

/*
 * Update freelist - commit to-be-freed blocks to bitmap
 */
void pfs3_update_freelist(struct pfs3_volume *vol)
{
    for (uint32_t i = 0; i < vol->alloc.tobefreed_index; i++) {
        uint32_t blocknr = vol->alloc.tobefreed[i][0];
        uint32_t count = vol->alloc.tobefreed[i][1];

        for (uint32_t j = 0; j < count; j++, blocknr++) {
            uint32_t bitnr = blocknr - vol->alloc.bitmap_start;
            uint32_t longnr = bitnr / 32;
            uint32_t bmseqnr = longnr / vol->longs_per_bmb;
            uint32_t bmoffset = longnr % vol->longs_per_bmb;

            /* Get bitmap block */
            uint32_t bmi_seqnr = bmseqnr / vol->indexes_per_block;
            uint32_t bmi_offset = bmseqnr % vol->indexes_per_block;
            uint32_t bmi_blocknr = pfs3_get_bitmap_index(vol, bmi_seqnr);
            if (!bmi_blocknr) continue;

            struct pfs3_cached_block *bmi_blk = pfs3_get_block(vol, bmi_blocknr, BLK_BMINDEX);
            if (!bmi_blk) continue;

            uint32_t *bmi_indexes = (uint32_t *)(bmi_blk->data + sizeof(struct pfs3_indexblock));
            uint32_t bm_blocknr = pfs3_be32(bmi_indexes[bmi_offset]);
            pfs3_release_block(bmi_blk);

            if (!bm_blocknr) continue;

            struct pfs3_cached_block *bm_blk = pfs3_get_block(vol, bm_blocknr, BLK_BITMAP);
            if (!bm_blk) continue;

            uint32_t *bitmap = (uint32_t *)(bm_blk->data + sizeof(struct pfs3_bitmapblock));
            uint32_t field = pfs3_be32(bitmap[bmoffset]);
            field |= (1U << (31 - (bitnr % 32)));
            bitmap[bmoffset] = pfs3_be32(field);
            pfs3_mark_dirty(vol, bm_blk);
            pfs3_release_block(bm_blk);
        }
    }

    vol->alloc.tobefreed_index = 0;

    /* Update rootblock */
    struct pfs3_rootblock *rb = (struct pfs3_rootblock *)vol->rootblock_data;
    rb->blocksfree = pfs3_be32(vol->alloc.blocks_free);
}

/*
 * Anode operations
 */
uint32_t pfs3_get_index_block(struct pfs3_volume *vol, uint32_t seqnr)
{
    if (vol->supermode) {
        uint32_t super_seqnr = seqnr / vol->indexes_per_block;
        uint32_t super_offset = seqnr % vol->indexes_per_block;

        if (super_seqnr > MAXSUPER || !vol->rblkext) {
            return 0;
        }

        uint32_t super_blocknr = pfs3_be32(vol->rblkext->superindex[super_seqnr]);
        if (!super_blocknr) {
            return 0;
        }

        struct pfs3_cached_block *super_blk = pfs3_get_block(vol, super_blocknr, BLK_SUPER);
        if (!super_blk) {
            return 0;
        }

        uint32_t *indexes = (uint32_t *)(super_blk->data + sizeof(struct pfs3_indexblock));
        uint32_t result = pfs3_be32(indexes[super_offset]);
        pfs3_release_block(super_blk);
        return result;
    } else {
        if (seqnr > MAXSMALLINDEXNR) {
            return 0;
        }
        uint32_t *indexes = (uint32_t *)(vol->rootblock_data + 96 + 5 * 4);
        return pfs3_be32(indexes[seqnr]);
    }
}

uint32_t pfs3_get_anode_block(struct pfs3_volume *vol, uint32_t seqnr)
{
    if (vol->supermode) {
        /* Super mode: two-level lookup through index blocks */
        uint32_t index_seqnr = seqnr / vol->indexes_per_block;
        uint32_t index_offset = seqnr % vol->indexes_per_block;

        DPRINTF("get_anode_block: seqnr=%u index_seqnr=%u index_offset=%u indexes_per_block=%u",
                seqnr, index_seqnr, index_offset, vol->indexes_per_block);

        uint32_t index_blocknr = pfs3_get_index_block(vol, index_seqnr);
        DPRINTF("get_anode_block: index_blocknr=%u", index_blocknr);
        if (!index_blocknr) {
            return 0;
        }

        struct pfs3_cached_block *index_blk = pfs3_get_block(vol, index_blocknr, BLK_INDEX);
        if (!index_blk) {
            DPRINTF("get_anode_block: failed to get index block");
            return 0;
        }

        uint32_t *indexes = (uint32_t *)(index_blk->data + sizeof(struct pfs3_indexblock));
        uint32_t result = pfs3_be32(indexes[index_offset]);
        DPRINTF("get_anode_block: result=%u", result);
        pfs3_release_block(index_blk);
        return result;
    } else {
        /* Small mode handling depends on MODE_EXTENSION */
        uint32_t *indexblocks = (uint32_t *)(vol->rootblock_data + 96 + 5 * 4);

        if (vol->options & MODE_EXTENSION) {
            /* With MODE_EXTENSION: indexblocks[] contains index block sector numbers,
             * and each index block contains anode block sector numbers */
            uint32_t index_seqnr = seqnr / vol->indexes_per_block;
            uint32_t index_offset = seqnr % vol->indexes_per_block;

            if (index_seqnr > MAXSMALLINDEXNR) {
                return 0;
            }

            uint32_t index_blocknr = pfs3_be32(indexblocks[index_seqnr]);

            DPRINTF("get_anode_block (small+ext): seqnr=%u index_seqnr=%u index_offset=%u index_blocknr=%u",
                    seqnr, index_seqnr, index_offset, index_blocknr);

            if (!index_blocknr) {
                return 0;
            }

            struct pfs3_cached_block *index_blk = pfs3_get_block(vol, index_blocknr, BLK_INDEX);
            if (!index_blk) {
                return 0;
            }

            uint32_t *indexes = (uint32_t *)(index_blk->data + sizeof(struct pfs3_indexblock));
            uint32_t result = pfs3_be32(indexes[index_offset]);
            DPRINTF("get_anode_block (small+ext): result=%u", result);
            pfs3_release_block(index_blk);
            return result;
        } else {
            /* Without MODE_EXTENSION: indexblocks[] directly contains anode block sectors */
            if (seqnr > MAXSMALLINDEXNR) {
                return 0;
            }

            uint32_t result = pfs3_be32(indexblocks[seqnr]);
            DPRINTF("get_anode_block (small): seqnr=%u -> sector %u", seqnr, result);
            return result;
        }
    }
}

uint32_t pfs3_get_bitmap_index(struct pfs3_volume *vol, uint32_t seqnr)
{
    if (seqnr > (vol->supermode ? MAXBITMAPINDEX : MAXSMALLBITMAPINDEX)) {
        return 0;
    }
    uint32_t *indexes = (uint32_t *)(vol->rootblock_data + 96);
    return pfs3_be32(indexes[seqnr]);
}

int pfs3_get_anode(struct pfs3_volume *vol, uint32_t anodenr, struct pfs3_canode *anode)
{
    uint32_t seqnr, offset;

    if (anodenr == 0) {
        memset(anode, 0, sizeof(*anode));
        return 0;
    }

    if (vol->options & MODE_SPLITTED_ANODES) {
        seqnr = (anodenr >> 16) & 0xFFFF;
        offset = anodenr & 0xFFFF;
    } else {
        seqnr = anodenr / vol->anodes_per_block;
        offset = anodenr % vol->anodes_per_block;
    }

    uint32_t ablock_nr = pfs3_get_anode_block(vol, seqnr);
    if (!ablock_nr) {
        return -EIO;
    }

    struct pfs3_cached_block *ablock = pfs3_get_block(vol, ablock_nr, BLK_ANODE);
    if (!ablock) {
        return -EIO;
    }

    struct pfs3_anodeblock *ab = (struct pfs3_anodeblock *)ablock->data;
    if (pfs3_be16(ab->id) != ABLKID) {
        pfs3_release_block(ablock);
        return -EIO;
    }

    struct pfs3_anode *nodes = (struct pfs3_anode *)(ablock->data + sizeof(struct pfs3_anodeblock));

    if (offset >= vol->anodes_per_block) {
        pfs3_release_block(ablock);
        return -EINVAL;
    }

    anode->clustersize = pfs3_be32(nodes[offset].clustersize);
    anode->blocknr = pfs3_be32(nodes[offset].blocknr);
    anode->next = pfs3_be32(nodes[offset].next);
    anode->nr = anodenr;

#ifdef DEBUG
    DPRINTF("get_anode: anodenr=%u seqnr=%u offset=%u -> blocknr=%u clustersize=%u next=%u",
            anodenr, seqnr, offset, anode->blocknr, anode->clustersize, anode->next);
#endif

    pfs3_release_block(ablock);
    return 0;
}

int pfs3_save_anode(struct pfs3_volume *vol, const struct pfs3_canode *anode)
{
    if (vol->readonly) {
        return -EROFS;
    }

    uint32_t seqnr, offset;

    if (vol->options & MODE_SPLITTED_ANODES) {
        seqnr = (anode->nr >> 16) & 0xFFFF;
        offset = anode->nr & 0xFFFF;
    } else {
        seqnr = anode->nr / vol->anodes_per_block;
        offset = anode->nr % vol->anodes_per_block;
    }

    DPRINTF("save_anode: nr=%u seqnr=%u offset=%u", anode->nr, seqnr, offset);

    uint32_t ablock_nr = pfs3_get_anode_block(vol, seqnr);
    DPRINTF("save_anode: ablock_nr=%u", ablock_nr);
    if (!ablock_nr) {
        return -EIO;
    }

    struct pfs3_cached_block *ablock = pfs3_get_block(vol, ablock_nr, BLK_ANODE);
    if (!ablock) {
        return -EIO;
    }

    struct pfs3_anode *nodes = (struct pfs3_anode *)(ablock->data + sizeof(struct pfs3_anodeblock));
    nodes[offset].clustersize = pfs3_be32(anode->clustersize);
    nodes[offset].blocknr = pfs3_be32(anode->blocknr);
    nodes[offset].next = pfs3_be32(anode->next);

    pfs3_mark_dirty(vol, ablock);
    pfs3_release_block(ablock);
    return 0;
}

/*
 * Allocate a new anode
 */
uint32_t pfs3_alloc_anode(struct pfs3_volume *vol, uint32_t connect_anode)
{
    (void)connect_anode;  /* Reserved for future use: connect to existing chain */

    if (vol->readonly) {
        return 0;
    }

    /* Search for free anode starting from current position */
    uint32_t seqnr = vol->curr_anode_seqnr;

    for (uint32_t round = 0; round < 65536; round++) {
        uint32_t ablock_nr = pfs3_get_anode_block(vol, seqnr);
        if (!ablock_nr) {
            /* Need to create new anode block */
            ablock_nr = pfs3_alloc_reserved_block(vol);
            if (!ablock_nr) {
                seqnr++;
                continue;
            }

            /* Initialize new anode block */
            uint8_t *newblock = calloc(1, vol->reserved_blksize);
            if (!newblock) {
                pfs3_free_reserved_block(vol, ablock_nr);
                return 0;
            }

            struct pfs3_anodeblock *ab = (struct pfs3_anodeblock *)newblock;
            ab->id = pfs3_be16(ABLKID);
            ab->seqnr = pfs3_be32(seqnr);

            /* Initialize all anodes as free (blocknr = ~0) */
            struct pfs3_anode *nodes = (struct pfs3_anode *)(newblock + sizeof(struct pfs3_anodeblock));
            for (uint32_t i = 0; i < vol->anodes_per_block; i++) {
                nodes[i].blocknr = pfs3_be32(~0U);
            }

            if (pfs3_write_reserved_block(vol, ablock_nr, newblock) != 0) {
                free(newblock);
                pfs3_free_reserved_block(vol, ablock_nr);
                return 0;
            }
            free(newblock);

            /* Update index block */
            uint32_t index_seqnr = seqnr / vol->indexes_per_block;
            uint32_t index_offset = seqnr % vol->indexes_per_block;
            uint32_t index_blocknr = pfs3_get_index_block(vol, index_seqnr);

            if (!index_blocknr) {
                /* Need to create index block too - complex, skip for now */
                pfs3_free_reserved_block(vol, ablock_nr);
                seqnr++;
                continue;
            }

            struct pfs3_cached_block *index_blk = pfs3_get_block(vol, index_blocknr, BLK_INDEX);
            if (index_blk) {
                uint32_t *indexes = (uint32_t *)(index_blk->data + sizeof(struct pfs3_indexblock));
                indexes[index_offset] = pfs3_be32(ablock_nr);
                pfs3_mark_dirty(vol, index_blk);
                pfs3_release_block(index_blk);
            }
        }

        struct pfs3_cached_block *ablock = pfs3_get_block(vol, ablock_nr, BLK_ANODE);
        if (!ablock) {
            seqnr++;
            continue;
        }

        struct pfs3_anode *nodes = (struct pfs3_anode *)(ablock->data + sizeof(struct pfs3_anodeblock));

        /* Find free anode in this block */
        for (uint32_t offset = 0; offset < vol->anodes_per_block; offset++) {
            if (pfs3_be32(nodes[offset].blocknr) == ~0U) {
                /* Found free anode */
                uint32_t new_anode;
                if (vol->options & MODE_SPLITTED_ANODES) {
                    new_anode = (seqnr << 16) | offset;
                } else {
                    new_anode = seqnr * vol->anodes_per_block + offset;
                }

                /* Skip reserved anodes (0-5) */
                if (new_anode <= ANODE_ROOTDIR) {
                    continue;
                }

                nodes[offset].clustersize = 0;
                nodes[offset].blocknr = pfs3_be32(~0U);
                nodes[offset].next = 0;
                pfs3_mark_dirty(vol, ablock);
                pfs3_release_block(ablock);

                vol->curr_anode_seqnr = seqnr;
                DPRINTF("Allocated anode %u", new_anode);
                return new_anode;
            }
        }

        pfs3_release_block(ablock);
        seqnr++;
    }

    return 0;
}

int pfs3_free_anode(struct pfs3_volume *vol, uint32_t anodenr)
{
    if (vol->readonly || anodenr <= ANODE_ROOTDIR) {
        return -EINVAL;
    }

    struct pfs3_canode anode;
    if (pfs3_get_anode(vol, anodenr, &anode) != 0) {
        return -EIO;
    }

    /* Mark as free */
    anode.blocknr = ~0U;
    anode.clustersize = 0;
    anode.next = 0;

    return pfs3_save_anode(vol, &anode);
}

struct pfs3_anodechain *pfs3_get_anodechain(struct pfs3_volume *vol, uint32_t anodenr)
{
    struct pfs3_anodechain *chain = calloc(1, sizeof(struct pfs3_anodechain));
    if (!chain) {
        return NULL;
    }

    if (pfs3_get_anode(vol, anodenr, &chain->head.an) != 0) {
        free(chain);
        return NULL;
    }

    struct pfs3_anodechain_node *current = &chain->head;
    while (current->an.next) {
        struct pfs3_anodechain_node *next = calloc(1, sizeof(struct pfs3_anodechain_node));
        if (!next) {
            pfs3_free_anodechain(chain);
            return NULL;
        }

        if (pfs3_get_anode(vol, current->an.next, &next->an) != 0) {
            free(next);
            pfs3_free_anodechain(chain);
            return NULL;
        }

        current->next = next;
        current = next;
    }

    return chain;
}

void pfs3_free_anodechain(struct pfs3_anodechain *chain)
{
    if (!chain) return;

    struct pfs3_anodechain_node *node = chain->head.next;
    while (node) {
        struct pfs3_anodechain_node *next = node->next;
        free(node);
        node = next;
    }

    free(chain);
}

/*
 * Allocate blocks to an anode chain
 */
int pfs3_alloc_blocks(struct pfs3_volume *vol, struct pfs3_anodechain *chain, uint32_t count)
{
    if (vol->readonly) {
        return -EROFS;
    }

    /* Find tail of chain */
    struct pfs3_anodechain_node *tail = &chain->head;
    while (tail->next) {
        tail = tail->next;
    }

    while (count > 0) {
        uint32_t blocknr = alloc_data_block(vol);
        if (!blocknr) {
            return -ENOSPC;
        }

        /* Check if we can extend current cluster */
        if (tail->an.blocknr != ~0U &&
            tail->an.blocknr + tail->an.clustersize == blocknr) {
            tail->an.clustersize++;
            pfs3_save_anode(vol, &tail->an);
        } else if (tail->an.blocknr == ~0U) {
            /* Initialize empty anode */
            tail->an.blocknr = blocknr;
            tail->an.clustersize = 1;
            tail->an.next = 0;
            pfs3_save_anode(vol, &tail->an);
        } else {
            /* Need new anode */
            uint32_t new_anodenr = pfs3_alloc_anode(vol, tail->an.nr);
            if (!new_anodenr) {
                free_data_block(vol, blocknr);
                return -ENOSPC;
            }

            tail->an.next = new_anodenr;
            pfs3_save_anode(vol, &tail->an);

            struct pfs3_anodechain_node *new_node = calloc(1, sizeof(*new_node));
            if (!new_node) {
                pfs3_free_anode(vol, new_anodenr);
                free_data_block(vol, blocknr);
                return -ENOMEM;
            }

            new_node->an.nr = new_anodenr;
            new_node->an.blocknr = blocknr;
            new_node->an.clustersize = 1;
            new_node->an.next = 0;
            pfs3_save_anode(vol, &new_node->an);

            tail->next = new_node;
            tail = new_node;
        }

        count--;
    }

    return 0;
}

/*
 * Free blocks from end of anode chain
 */
int pfs3_free_blocks(struct pfs3_volume *vol, struct pfs3_anodechain *chain, uint32_t count)
{
    if (vol->readonly) {
        return -EROFS;
    }

    while (count > 0) {
        /* Find tail and its predecessor */
        struct pfs3_anodechain_node *prev = NULL;
        struct pfs3_anodechain_node *tail = &chain->head;
        while (tail->next) {
            prev = tail;
            tail = tail->next;
        }

        if (tail->an.clustersize == 0) {
            break;
        }

        /* Free blocks from tail */
        uint32_t to_free = (count < tail->an.clustersize) ? count : tail->an.clustersize;
        for (uint32_t i = 0; i < to_free; i++) {
            free_data_block(vol, tail->an.blocknr + tail->an.clustersize - 1 - i);
        }
        tail->an.clustersize -= to_free;
        count -= to_free;

        if (tail->an.clustersize == 0 && prev) {
            /* Remove empty anode */
            prev->an.next = 0;
            pfs3_save_anode(vol, &prev->an);
            pfs3_free_anode(vol, tail->an.nr);
            prev->next = NULL;
            free(tail);
        } else {
            pfs3_save_anode(vol, &tail->an);
        }
    }

    return 0;
}

/*
 * Directory entry parsing
 */
static void parse_extrafields(const uint8_t *data, size_t len, struct pfs3_fileinfo *info)
{
    if (len < sizeof(struct pfs3_extrafields)) {
        return;
    }

    const struct pfs3_extrafields *ef = (const struct pfs3_extrafields *)data;
    info->uid = pfs3_be16(ef->uid);
    info->gid = pfs3_be16(ef->gid);
    info->protection |= pfs3_be32(ef->prot) << 8;

    if (info->size <= 0xFFFFFFFF) {
        uint64_t fsizex = pfs3_be16(ef->fsizex);
        info->size |= (fsizex << 32);
    }
}

static int parse_direntry(struct pfs3_volume *vol, const uint8_t *data,
                          struct pfs3_fileinfo *info)
{
    const struct pfs3_direntry *de = (const struct pfs3_direntry *)data;

    memset(info, 0, sizeof(*info));

    info->anode = pfs3_be32(de->anode);
    info->type = de->type;
    info->size = pfs3_be32(de->fsize);
    info->protection = de->protection;
    info->mtime = pfs3_amiga_to_unix_time(
        pfs3_be16(de->creationday),
        pfs3_be16(de->creationminute),
        pfs3_be16(de->creationtick)
    );

    const size_t NAME_OFFSET = 18;
    uint8_t namelen = de->nlength;
    if (namelen > FNSIZE) namelen = FNSIZE;
    memcpy(info->name, &data[NAME_OFFSET], namelen);
    info->name[namelen] = '\0';

    const uint8_t *comment_ptr = &data[NAME_OFFSET + namelen];
    uint8_t commentlen = *comment_ptr++;
    if (commentlen > CMSIZE) commentlen = CMSIZE;
    memcpy(info->comment, comment_ptr, commentlen);
    info->comment[commentlen] = '\0';

    if (vol->dir_extension) {
        const uint8_t *extra = comment_ptr + commentlen;
        size_t used = extra - data;
        if (de->next > used) {
            parse_extrafields(extra, de->next - used, info);
        }
    }

    return 0;
}

/*
 * Read directory contents
 */
int pfs3_readdir(struct pfs3_volume *vol, uint32_t dir_anode,
                 int (*callback)(const struct pfs3_fileinfo *info, void *data),
                 void *data)
{
    struct pfs3_anodechain *chain = pfs3_get_anodechain(vol, dir_anode);
    if (!chain) {
        return -EIO;
    }

    int result = 0;
    struct pfs3_anodechain_node *node = &chain->head;

    while (node && result == 0) {
        for (uint32_t i = 0; i < node->an.clustersize && result == 0; i++) {
            uint32_t blocknr = node->an.blocknr + i;

            struct pfs3_cached_block *dirblk = pfs3_get_block(vol, blocknr, BLK_DIR);
            if (!dirblk) {
                result = -EIO;
                break;
            }

            struct pfs3_dirblock *db = (struct pfs3_dirblock *)dirblk->data;
            if (pfs3_be16(db->id) != DBLKID) {
                pfs3_release_block(dirblk);
                result = -EIO;
                break;
            }

            size_t entry_space = vol->reserved_blksize - sizeof(struct pfs3_dirblock);
            const uint8_t *entries = dirblk->data + sizeof(struct pfs3_dirblock);
            size_t offset = 0;

            while (offset < entry_space) {
                const struct pfs3_direntry *de = (const struct pfs3_direntry *)(entries + offset);

                if (de->next == 0) break;

                struct pfs3_fileinfo info;
                if (parse_direntry(vol, entries + offset, &info) == 0) {
                    info.dir_anode = dir_anode;
                    info.dir_block = blocknr;
                    info.entry_offset = sizeof(struct pfs3_dirblock) + offset;
                    result = callback(&info, data);
                    if (result != 0) break;
                }

                offset += de->next;
            }

            pfs3_release_block(dirblk);
        }

        node = node->next;
    }

    pfs3_free_anodechain(chain);
    return result;
}

struct lookup_data {
    const char *name;
    struct pfs3_fileinfo *result;
    int found;
};

static int lookup_callback(const struct pfs3_fileinfo *info, void *data)
{
    struct lookup_data *ld = data;
    if (strcasecmp(info->name, ld->name) == 0) {
        *ld->result = *info;
        ld->found = 1;
        return 1;
    }
    return 0;
}

int pfs3_lookup(struct pfs3_volume *vol, uint32_t dir_anode, const char *name,
                struct pfs3_fileinfo *info)
{
    struct lookup_data ld = { .name = name, .result = info, .found = 0 };
    pfs3_readdir(vol, dir_anode, lookup_callback, &ld);
    return ld.found ? 0 : -ENOENT;
}

/*
 * Create directory entry
 */
static size_t calc_entry_size(struct pfs3_volume *vol, const char *name, const char *comment)
{
    size_t size = 18;  /* Fixed header */
    size += strlen(name);
    size += 1 + (comment ? strlen(comment) : 0);  /* commentlen + comment */
    if (vol->dir_extension) {
        size += sizeof(struct pfs3_extrafields);
    }
    return size;
}

static int make_direntry(struct pfs3_volume *vol, uint8_t *buf, size_t entry_size,
                         const char *name, int8_t type, uint32_t anode,
                         uint64_t size, uint32_t protection)
{
    memset(buf, 0, entry_size);

    struct pfs3_direntry *de = (struct pfs3_direntry *)buf;
    de->next = entry_size;
    de->type = type;
    de->anode = pfs3_be32(anode);
    de->fsize = pfs3_be32((uint32_t)(size & 0xFFFFFFFF));

    uint16_t days, mins, ticks;
    pfs3_unix_to_amiga_time(time(NULL), &days, &mins, &ticks);
    de->creationday = pfs3_be16(days);
    de->creationminute = pfs3_be16(mins);
    de->creationtick = pfs3_be16(ticks);
    de->protection = protection & 0xFF;

    size_t namelen = strlen(name);
    if (namelen > (vol->longfn ? FNSIZE : 31)) {
        namelen = vol->longfn ? FNSIZE : 31;
    }
    de->nlength = namelen;
    memcpy(buf + 18, name, namelen);
    buf[18 + namelen] = 0;  /* commentlen = 0 */

    if (vol->dir_extension) {
        struct pfs3_extrafields *ef = (struct pfs3_extrafields *)(buf + 18 + namelen + 1);
        ef->uid = pfs3_be16(getuid());
        ef->gid = pfs3_be16(getgid());
        ef->prot = pfs3_be32((protection >> 8) & 0xFFFFFF);
        ef->fsizex = pfs3_be16((size >> 32) & 0xFFFF);
    }

    return 0;
}

int pfs3_create_entry(struct pfs3_volume *vol, uint32_t dir_anode, const char *name,
                      int8_t type, uint32_t *new_anode)
{
    if (vol->readonly) {
        return -EROFS;
    }

    /* Check if entry already exists */
    struct pfs3_fileinfo existing;
    if (pfs3_lookup(vol, dir_anode, name, &existing) == 0) {
        return -EEXIST;
    }

    /* Allocate anode for new entry */
    uint32_t anode = pfs3_alloc_anode(vol, 0);
    if (!anode) {
        return -ENOSPC;
    }

    /* Initialize anode */
    struct pfs3_canode ca = {
        .nr = anode,
        .blocknr = ~0U,
        .clustersize = 0,
        .next = 0
    };

    if (type == ST_USERDIR) {
        /* Allocate directory block */
        uint32_t dirblk = pfs3_alloc_reserved_block(vol);
        if (!dirblk) {
            pfs3_free_anode(vol, anode);
            return -ENOSPC;
        }

        /* Initialize directory block */
        uint8_t *blkdata = calloc(1, vol->reserved_blksize);
        if (!blkdata) {
            pfs3_free_reserved_block(vol, dirblk);
            pfs3_free_anode(vol, anode);
            return -ENOMEM;
        }

        struct pfs3_dirblock *db = (struct pfs3_dirblock *)blkdata;
        db->id = pfs3_be16(DBLKID);
        db->anodenr = pfs3_be32(anode);
        db->parent = pfs3_be32(dir_anode);

        if (pfs3_write_reserved_block(vol, dirblk, blkdata) != 0) {
            free(blkdata);
            pfs3_free_reserved_block(vol, dirblk);
            pfs3_free_anode(vol, anode);
            return -EIO;
        }
        free(blkdata);

        ca.blocknr = dirblk;
        ca.clustersize = 1;
    }

    if (pfs3_save_anode(vol, &ca) != 0) {
        if (ca.blocknr != ~0U) pfs3_free_reserved_block(vol, ca.blocknr);
        pfs3_free_anode(vol, anode);
        return -EIO;
    }

    /* Create directory entry */
    size_t entry_size = calc_entry_size(vol, name, NULL);
    uint8_t *entry_buf = calloc(1, entry_size);
    if (!entry_buf) {
        if (ca.blocknr != ~0U) pfs3_free_reserved_block(vol, ca.blocknr);
        pfs3_free_anode(vol, anode);
        return -ENOMEM;
    }

    make_direntry(vol, entry_buf, entry_size, name, type, anode, 0, 0);

    /* Find space in directory */
    struct pfs3_anodechain *chain = pfs3_get_anodechain(vol, dir_anode);
    if (!chain) {
        free(entry_buf);
        if (ca.blocknr != ~0U) pfs3_free_reserved_block(vol, ca.blocknr);
        pfs3_free_anode(vol, anode);
        return -EIO;
    }

    int result = -ENOSPC;
    struct pfs3_anodechain_node *node = &chain->head;

    while (node && result == -ENOSPC) {
        for (uint32_t i = 0; i < node->an.clustersize && result == -ENOSPC; i++) {
            uint32_t blocknr = node->an.blocknr + i;

            struct pfs3_cached_block *dirblk = pfs3_get_block(vol, blocknr, BLK_DIR);
            if (!dirblk) continue;

            struct pfs3_dirblock *db = (struct pfs3_dirblock *)dirblk->data;
            if (pfs3_be16(db->id) != DBLKID) {
                pfs3_release_block(dirblk);
                continue;
            }

            /* Find end of entries and check for space */
            size_t entry_space = vol->reserved_blksize - sizeof(struct pfs3_dirblock);
            uint8_t *entries = dirblk->data + sizeof(struct pfs3_dirblock);
            size_t offset = 0;

            while (offset < entry_space) {
                struct pfs3_direntry *de = (struct pfs3_direntry *)(entries + offset);
                if (de->next == 0) {
                    /* Check if there's room */
                    if (offset + entry_size + 1 <= entry_space) {
                        memcpy(entries + offset, entry_buf, entry_size);
                        entries[offset + entry_size] = 0;  /* Next entry marker */
                        pfs3_mark_dirty(vol, dirblk);
                        result = 0;
                    }
                    break;
                }
                offset += de->next;
            }

            pfs3_release_block(dirblk);
        }
        node = node->next;
    }

    /* If no space found, allocate new directory block */
    if (result == -ENOSPC) {
        uint32_t new_dirblk = pfs3_alloc_reserved_block(vol);
        if (new_dirblk) {
            uint8_t *blkdata = calloc(1, vol->reserved_blksize);
            if (blkdata) {
                struct pfs3_dirblock *db = (struct pfs3_dirblock *)blkdata;
                db->id = pfs3_be16(DBLKID);
                db->anodenr = pfs3_be32(dir_anode);
                db->parent = pfs3_be32(dir_anode);  /* Self for continuation blocks */

                memcpy(blkdata + sizeof(struct pfs3_dirblock), entry_buf, entry_size);
                blkdata[sizeof(struct pfs3_dirblock) + entry_size] = 0;

                if (pfs3_write_reserved_block(vol, new_dirblk, blkdata) == 0) {
                    /* Link to chain */
                    if (pfs3_alloc_blocks(vol, chain, 0) == 0) {
                        /* Update last anode to point to new block */
                        struct pfs3_anodechain_node *tail = &chain->head;
                        while (tail->next) tail = tail->next;

                        if (tail->an.blocknr == ~0U) {
                            tail->an.blocknr = new_dirblk;
                            tail->an.clustersize = 1;
                        } else {
                            uint32_t new_an = pfs3_alloc_anode(vol, tail->an.nr);
                            if (new_an) {
                                tail->an.next = new_an;
                                pfs3_save_anode(vol, &tail->an);

                                struct pfs3_canode newca = {
                                    .nr = new_an,
                                    .blocknr = new_dirblk,
                                    .clustersize = 1,
                                    .next = 0
                                };
                                pfs3_save_anode(vol, &newca);
                                result = 0;
                            }
                        }
                        pfs3_save_anode(vol, &tail->an);
                        result = 0;
                    }
                }
                free(blkdata);
            }
            if (result != 0) {
                pfs3_free_reserved_block(vol, new_dirblk);
            }
        }
    }

    pfs3_free_anodechain(chain);
    free(entry_buf);

    if (result != 0) {
        if (ca.blocknr != ~0U) pfs3_free_reserved_block(vol, ca.blocknr);
        pfs3_free_anode(vol, anode);
        return result;
    }

    *new_anode = anode;
    vol->dirty = true;
    return 0;
}

/*
 * Remove directory entry
 */
int pfs3_remove_entry(struct pfs3_volume *vol, uint32_t dir_anode, const char *name)
{
    if (vol->readonly) {
        return -EROFS;
    }

    /* Find the entry */
    struct pfs3_fileinfo info;
    if (pfs3_lookup(vol, dir_anode, name, &info) != 0) {
        return -ENOENT;
    }

    /* Check if directory is empty */
    if (info.type == ST_USERDIR) {
        struct pfs3_anodechain *subchain = pfs3_get_anodechain(vol, info.anode);
        if (subchain) {
            bool empty = true;
            if (subchain->head.an.clustersize > 0) {
                struct pfs3_cached_block *blk = pfs3_get_block(vol, subchain->head.an.blocknr, BLK_DIR);
                if (blk) {
                    uint8_t *entries = blk->data + sizeof(struct pfs3_dirblock);
                    struct pfs3_direntry *de = (struct pfs3_direntry *)entries;
                    if (de->next != 0) {
                        empty = false;
                    }
                    pfs3_release_block(blk);
                }
            }
            pfs3_free_anodechain(subchain);
            if (!empty) {
                return -ENOTEMPTY;
            }
        }
    }

    /* Get directory block containing entry */
    struct pfs3_cached_block *dirblk = pfs3_get_block(vol, info.dir_block, BLK_DIR);
    if (!dirblk) {
        return -EIO;
    }

    /* Find and remove entry */
    uint8_t *entries = dirblk->data + sizeof(struct pfs3_dirblock);
    size_t entry_space = vol->reserved_blksize - sizeof(struct pfs3_dirblock);
    size_t offset = info.entry_offset - sizeof(struct pfs3_dirblock);

    struct pfs3_direntry *de = (struct pfs3_direntry *)(entries + offset);
    size_t entry_size = de->next;

    /* Find next entry */
    size_t next_offset = offset + entry_size;
    size_t remaining = 0;

    if (next_offset < entry_space) {
        struct pfs3_direntry *next_de = (struct pfs3_direntry *)(entries + next_offset);
        if (next_de->next != 0) {
            /* Calculate remaining data size */
            size_t scan = next_offset;
            while (scan < entry_space) {
                struct pfs3_direntry *scan_de = (struct pfs3_direntry *)(entries + scan);
                if (scan_de->next == 0) {
                    remaining = scan - next_offset + 1;
                    break;
                }
                scan += scan_de->next;
            }
        }
    }

    /* Shift remaining entries */
    if (remaining > 0) {
        memmove(entries + offset, entries + next_offset, remaining);
    }

    /* Clear freed space */
    memset(entries + offset + remaining, 0, entry_size);

    /* If this was the only entry, set next=0 at start */
    if (offset == 0 && remaining == 0) {
        entries[0] = 0;
    }

    pfs3_mark_dirty(vol, dirblk);
    pfs3_release_block(dirblk);

    /* Free file's blocks */
    if (info.type == ST_FILE || info.type == ST_ROLLOVERFILE) {
        struct pfs3_anodechain *fchain = pfs3_get_anodechain(vol, info.anode);
        if (fchain) {
            /* Calculate total blocks */
            uint32_t total_blocks = 0;
            for (struct pfs3_anodechain_node *n = &fchain->head; n; n = n->next) {
                total_blocks += n->an.clustersize;
            }
            pfs3_free_blocks(vol, fchain, total_blocks);
            pfs3_free_anodechain(fchain);
        }
    } else if (info.type == ST_USERDIR) {
        /* Free directory blocks */
        struct pfs3_anodechain *dchain = pfs3_get_anodechain(vol, info.anode);
        if (dchain) {
            for (struct pfs3_anodechain_node *n = &dchain->head; n; n = n->next) {
                for (uint32_t i = 0; i < n->an.clustersize; i++) {
                    pfs3_free_reserved_block(vol, n->an.blocknr + i);
                }
            }
            pfs3_free_anodechain(dchain);
        }
    }

    /* Free anode */
    pfs3_free_anode(vol, info.anode);

    vol->dirty = true;
    return 0;
}

/*
 * File read
 */
ssize_t pfs3_read_file(struct pfs3_volume *vol, uint32_t file_anode,
                       uint64_t file_size, void *buf, size_t size, off_t offset)
{
    if ((uint64_t)offset >= file_size) {
        return 0;
    }

    if ((uint64_t)offset + size > file_size) {
        size = file_size - offset;
    }

    struct pfs3_anodechain *chain = pfs3_get_anodechain(vol, file_anode);
    if (!chain) {
        return -EIO;
    }

    uint8_t *blockbuf = malloc(vol->block_size);
    if (!blockbuf) {
        pfs3_free_anodechain(chain);
        return -ENOMEM;
    }

    ssize_t bytes_read = 0;
    struct pfs3_anodechain_node *node = &chain->head;
    uint64_t file_offset = 0;

    while (node && size > 0) {
        uint64_t cluster_bytes = (uint64_t)node->an.clustersize * vol->block_size;

        if (file_offset + cluster_bytes <= (uint64_t)offset) {
            file_offset += cluster_bytes;
            node = node->next;
            continue;
        }

        for (uint32_t i = 0; i < node->an.clustersize && size > 0; i++) {
            uint64_t block_start = file_offset + (uint64_t)i * vol->block_size;
            uint64_t block_end = block_start + vol->block_size;

            if (block_end <= (uint64_t)offset) {
                continue;
            }

            uint32_t blocknr = node->an.blocknr + i;

            if (pfs3_read_block(vol, blocknr, blockbuf, vol->block_size) != 0) {
                free(blockbuf);
                pfs3_free_anodechain(chain);
                return bytes_read > 0 ? bytes_read : -EIO;
            }

            size_t block_offset = 0;
            if ((uint64_t)offset > block_start) {
                block_offset = offset - block_start;
            }

            size_t to_copy = vol->block_size - block_offset;
            if (to_copy > size) {
                to_copy = size;
            }

            memcpy((uint8_t *)buf + bytes_read, blockbuf + block_offset, to_copy);
            bytes_read += to_copy;
            size -= to_copy;
            offset += to_copy;
        }

        file_offset += cluster_bytes;
        node = node->next;
    }

    free(blockbuf);
    pfs3_free_anodechain(chain);
    return bytes_read;
}

/*
 * File write
 */
ssize_t pfs3_write_file(struct pfs3_volume *vol, uint32_t file_anode,
                        uint64_t *file_size, const void *buf, size_t size, off_t offset)
{
    if (vol->readonly) {
        return -EROFS;
    }

    struct pfs3_anodechain *chain = pfs3_get_anodechain(vol, file_anode);
    if (!chain) {
        return -EIO;
    }

    /* Calculate current allocated blocks */
    uint64_t allocated_bytes = 0;
    for (struct pfs3_anodechain_node *n = &chain->head; n; n = n->next) {
        if (n->an.blocknr != ~0U) {
            allocated_bytes += (uint64_t)n->an.clustersize * vol->block_size;
        }
    }

    /* Extend file if needed */
    uint64_t needed_bytes = offset + size;
    if (needed_bytes > allocated_bytes) {
        uint32_t needed_blocks = (needed_bytes + vol->block_size - 1) / vol->block_size;
        uint32_t current_blocks = allocated_bytes / vol->block_size;

        int ret = pfs3_alloc_blocks(vol, chain, needed_blocks - current_blocks);
        if (ret != 0) {
            pfs3_free_anodechain(chain);
            return ret;
        }

        /* Re-get chain with new blocks */
        pfs3_free_anodechain(chain);
        chain = pfs3_get_anodechain(vol, file_anode);
        if (!chain) {
            return -EIO;
        }
    }

    uint8_t *blockbuf = malloc(vol->block_size);
    if (!blockbuf) {
        pfs3_free_anodechain(chain);
        return -ENOMEM;
    }

    ssize_t bytes_written = 0;
    struct pfs3_anodechain_node *node = &chain->head;
    uint64_t file_offset = 0;

    while (node && size > 0) {
        uint64_t cluster_bytes = (uint64_t)node->an.clustersize * vol->block_size;

        if (file_offset + cluster_bytes <= (uint64_t)offset) {
            file_offset += cluster_bytes;
            node = node->next;
            continue;
        }

        for (uint32_t i = 0; i < node->an.clustersize && size > 0; i++) {
            uint64_t block_start = file_offset + (uint64_t)i * vol->block_size;
            uint64_t block_end = block_start + vol->block_size;

            if (block_end <= (uint64_t)offset) {
                continue;
            }

            uint32_t blocknr = node->an.blocknr + i;
            size_t block_offset = 0;

            if ((uint64_t)offset > block_start) {
                block_offset = offset - block_start;
            }

            size_t to_write = vol->block_size - block_offset;
            if (to_write > size) {
                to_write = size;
            }

            /* Read block if partial write */
            if (block_offset > 0 || to_write < vol->block_size) {
                if (pfs3_read_block(vol, blocknr, blockbuf, vol->block_size) != 0) {
                    memset(blockbuf, 0, vol->block_size);
                }
            }

            memcpy(blockbuf + block_offset, (const uint8_t *)buf + bytes_written, to_write);

            if (pfs3_write_block(vol, blocknr, blockbuf, vol->block_size) != 0) {
                free(blockbuf);
                pfs3_free_anodechain(chain);
                return bytes_written > 0 ? bytes_written : -EIO;
            }

            bytes_written += to_write;
            size -= to_write;
            offset += to_write;
        }

        file_offset += cluster_bytes;
        node = node->next;
    }

    free(blockbuf);
    pfs3_free_anodechain(chain);

    /* Update file size if extended */
    if ((uint64_t)(offset) > *file_size) {
        *file_size = offset;
    }

    vol->dirty = true;
    return bytes_written;
}

/*
 * Truncate file
 */
int pfs3_truncate_file(struct pfs3_volume *vol, uint32_t file_anode, uint64_t *file_size,
                       off_t new_size)
{
    if (vol->readonly) {
        return -EROFS;
    }

    struct pfs3_anodechain *chain = pfs3_get_anodechain(vol, file_anode);
    if (!chain) {
        return -EIO;
    }

    /* Calculate current blocks */
    uint32_t current_blocks = 0;
    for (struct pfs3_anodechain_node *n = &chain->head; n; n = n->next) {
        if (n->an.blocknr != ~0U) {
            current_blocks += n->an.clustersize;
        }
    }

    uint32_t needed_blocks = (new_size + vol->block_size - 1) / vol->block_size;

    if (needed_blocks < current_blocks) {
        /* Shrink */
        pfs3_free_blocks(vol, chain, current_blocks - needed_blocks);
    } else if (needed_blocks > current_blocks) {
        /* Grow */
        int ret = pfs3_alloc_blocks(vol, chain, needed_blocks - current_blocks);
        if (ret != 0) {
            pfs3_free_anodechain(chain);
            return ret;
        }
    }

    pfs3_free_anodechain(chain);
    *file_size = new_size;
    vol->dirty = true;
    return 0;
}

/*
 * Update directory entry
 */
int pfs3_update_entry(struct pfs3_volume *vol, const struct pfs3_fileinfo *info)
{
    if (vol->readonly) {
        return -EROFS;
    }

    struct pfs3_cached_block *dirblk = pfs3_get_block(vol, info->dir_block, BLK_DIR);
    if (!dirblk) {
        return -EIO;
    }

    uint8_t *entry = dirblk->data + info->entry_offset;
    struct pfs3_direntry *de = (struct pfs3_direntry *)entry;

    /* Update size */
    de->fsize = pfs3_be32((uint32_t)(info->size & 0xFFFFFFFF));

    /* Update time */
    uint16_t days, mins, ticks;
    pfs3_unix_to_amiga_time(info->mtime, &days, &mins, &ticks);
    de->creationday = pfs3_be16(days);
    de->creationminute = pfs3_be16(mins);
    de->creationtick = pfs3_be16(ticks);

    /* Update protection */
    de->protection = info->protection & 0xFF;

    /* Update extra fields if present */
    if (vol->dir_extension) {
        size_t name_offset = 18 + de->nlength;
        uint8_t commentlen = entry[name_offset];
        struct pfs3_extrafields *ef = (struct pfs3_extrafields *)(entry + name_offset + 1 + commentlen);
        ef->uid = pfs3_be16(info->uid);
        ef->gid = pfs3_be16(info->gid);
        ef->prot = pfs3_be32((info->protection >> 8) & 0xFFFFFF);
        ef->fsizex = pfs3_be16((info->size >> 32) & 0xFFFF);
    }

    pfs3_mark_dirty(vol, dirblk);
    pfs3_release_block(dirblk);
    return 0;
}

/*
 * Atomic update - commit all changes to disk
 */
int pfs3_update_disk(struct pfs3_volume *vol)
{
    if (!vol->dirty || vol->readonly) {
        return 0;
    }

    DPRINTF("Updating disk...");

    /* Update free list */
    pfs3_update_freelist(vol);

    /* Flush all dirty cached blocks */
    int ret = pfs3_flush_cache(vol);
    if (ret != 0) {
        return ret;
    }

    /* Commit reserved to-be-freed */
    commit_reserved_tobefreed(vol);

    /* Update rootblock */
    struct pfs3_rootblock *rb = (struct pfs3_rootblock *)vol->rootblock_data;
    rb->blocksfree = pfs3_be32(vol->alloc.blocks_free);
    rb->reserved_free = pfs3_be32(vol->alloc.reserved_free);
    rb->roving_ptr = pfs3_be32(vol->alloc.roving_ptr);

    /* Increment datestamp */
    uint32_t datestamp = pfs3_be32(rb->datestamp) + 1;
    rb->datestamp = pfs3_be32(datestamp);

    /* Write rootblock */
    ret = pfs3_write_block(vol, 2, vol->rootblock_data, vol->rootblock_size);
    if (ret != 0) {
        return ret;
    }

    /* Sync to disk */
    fsync(vol->fd);

    vol->dirty = false;
    DPRINTF("Disk updated, datestamp=%u", datestamp);
    return 0;
}

int pfs3_sync(struct pfs3_volume *vol)
{
    return pfs3_update_disk(vol);
}

/*
 * Mount/unmount
 */
struct pfs3_volume *pfs3_mount(const char *device, uint64_t offset, bool readonly)
{
    struct pfs3_volume *vol = calloc(1, sizeof(struct pfs3_volume));
    if (!vol) {
        return NULL;
    }

    vol->readonly = readonly;
    vol->cache_max = CACHE_MAX_BLOCKS;

    int flags = readonly ? O_RDONLY : O_RDWR;
    vol->fd = open(device, flags);
    if (vol->fd < 0) {
        free(vol);
        return NULL;
    }

    struct stat st;
    if (fstat(vol->fd, &st) < 0) {
        close(vol->fd);
        free(vol);
        return NULL;
    }

    if (S_ISBLK(st.st_mode)) {
        uint64_t size;
        if (ioctl(vol->fd, BLKGETSIZE64, &size) < 0) {
            close(vol->fd);
            free(vol);
            return NULL;
        }
        vol->disk_size = size;
    } else {
        vol->disk_size = st.st_size;
    }

    vol->block_size = 512;
    vol->block_shift = 9;
    vol->partition_start = offset;

    /* Read boot block */
    struct pfs3_bootblock bootblock;
    if (pfs3_read_raw(vol, offset, &bootblock, sizeof(bootblock)) != 0) {
        close(vol->fd);
        free(vol);
        return NULL;
    }

    uint32_t disktype = pfs3_be32(bootblock.disktype);
    bool bootblock_valid = (disktype == ID_PFS_DISK || disktype == ID_PFS2_DISK ||
                            disktype == ID_MUAF_DISK || disktype == ID_MUPFS_DISK);

    /* Read rootblock */
    uint8_t rootbuf[512];
    if (pfs3_read_raw(vol, offset + 2 * 512, rootbuf, 512) != 0) {
        close(vol->fd);
        free(vol);
        return NULL;
    }

    struct pfs3_rootblock *rb = (struct pfs3_rootblock *)rootbuf;

    /* Re-check disktype from rootblock */
    disktype = pfs3_be32(rb->disktype);
    bool rootblock_valid = (disktype == ID_PFS_DISK || disktype == ID_PFS2_DISK ||
                            disktype == ID_MUAF_DISK || disktype == ID_MUPFS_DISK);

    /* Either bootblock or rootblock must have valid PFS signature */
    if (!bootblock_valid && !rootblock_valid) {
        DPRINTF("Not a PFS3 disk: boot=0x%08x root=0x%08x",
                pfs3_be32(bootblock.disktype), disktype);
        close(vol->fd);
        free(vol);
        return NULL;
    }

    vol->reserved_blksize = pfs3_be16(rb->reserved_blksize);
    vol->options = pfs3_be32(rb->options);
    vol->first_reserved = pfs3_be32(rb->firstreserved);
    vol->last_reserved = pfs3_be32(rb->lastreserved);
    vol->extension_block = pfs3_be32(rb->extension);

    if (vol->reserved_blksize != 1024 && vol->reserved_blksize != 2048 &&
        vol->reserved_blksize != 4096) {
        DPRINTF("Invalid reserved block size: %u", vol->reserved_blksize);
        close(vol->fd);
        free(vol);
        return NULL;
    }

    if (disktype == ID_PFS2_DISK) {
        vol->block_size = 512;
        vol->block_shift = 9;
    }

    /* Calculate res_cluster */
    vol->res_cluster = vol->reserved_blksize / vol->block_size;
    if (vol->res_cluster < 1) vol->res_cluster = 1;

    /* Read complete rootblock */
    uint16_t rblkcluster = pfs3_be16(rb->rblkcluster);
    vol->rootblock_size = (size_t)rblkcluster * vol->block_size;
    if (vol->rootblock_size < vol->reserved_blksize) {
        vol->rootblock_size = vol->reserved_blksize;
    }

    vol->rootblock_data = malloc(vol->rootblock_size);
    if (!vol->rootblock_data) {
        close(vol->fd);
        free(vol);
        return NULL;
    }

    if (pfs3_read_raw(vol, offset + 2 * vol->block_size, vol->rootblock_data, vol->rootblock_size) != 0) {
        free(vol->rootblock_data);
        close(vol->fd);
        free(vol);
        return NULL;
    }

    rb = (struct pfs3_rootblock *)vol->rootblock_data;

    /* Initialize allocation data */
    vol->alloc.blocks_free = pfs3_be32(rb->blocksfree);
    vol->alloc.reserved_free = pfs3_be32(rb->reserved_free);
    vol->alloc.roving_ptr = pfs3_be32(rb->roving_ptr);
    vol->alloc.bitmap_start = vol->last_reserved + 1;
    vol->num_reserved = (vol->last_reserved - vol->first_reserved + 1) / vol->res_cluster;

    /* Calculate derived values */
    vol->anodes_per_block = (vol->reserved_blksize - sizeof(struct pfs3_anodeblock)) /
                            sizeof(struct pfs3_anode);
    vol->indexes_per_block = (vol->reserved_blksize - sizeof(struct pfs3_indexblock)) /
                             sizeof(uint32_t);
    vol->longs_per_bmb = (vol->reserved_blksize / 4) - 3;

    vol->supermode = (vol->options & MODE_SUPERINDEX) != 0;
    vol->longfn = (vol->options & MODE_LONGFN) != 0;
    vol->largefile = (vol->options & MODE_LARGEFILE) != 0;
    vol->dir_extension = (vol->options & MODE_DIR_EXTENSION) != 0;

    vol->data_start = vol->last_reserved + 1;
    vol->num_blocks = pfs3_be32(rb->disksize);
    if (vol->num_blocks == 0) {
        vol->num_blocks = vol->disk_size / vol->block_size;
    }

    /* Calculate number of bitmap blocks */
    uint32_t data_blocks = vol->num_blocks - vol->data_start;
    vol->alloc.num_bitmap_blocks = (data_blocks + vol->longs_per_bmb * 32 - 1) / (vol->longs_per_bmb * 32);

    /* Extract volume name */
    uint8_t namelen = vol->rootblock_data[20];
    if (namelen > DNSIZE) namelen = DNSIZE;
    memcpy(vol->name, vol->rootblock_data + 21, namelen);
    vol->name[namelen] = '\0';

    /* Read root block extension */
    if (vol->options & MODE_EXTENSION) {
        vol->rblkext_data = malloc(vol->reserved_blksize);
        if (vol->rblkext_data) {
            if (pfs3_read_reserved_block(vol, vol->extension_block, vol->rblkext_data) == 0) {
                vol->rblkext = (struct pfs3_rootblockextension *)vol->rblkext_data;
                if (pfs3_be16(vol->rblkext->id) != EXTENSIONID) {
                    free(vol->rblkext_data);
                    vol->rblkext = NULL;
                    vol->rblkext_data = NULL;
                } else {
                    vol->alloc.res_roving = pfs3_be32(vol->rblkext->reserved_roving);
                    vol->alloc.rovingbit = pfs3_be16(vol->rblkext->rovingbit);
                    vol->curr_anode_seqnr = pfs3_be16(vol->rblkext->curranseqnr);
                }
            } else {
                free(vol->rblkext_data);
                vol->rblkext_data = NULL;
            }
        }
    }

    DPRINTF("Mounted PFS3 volume '%s' %s", vol->name, readonly ? "(read-only)" : "(read-write)");

    return vol;
}

void pfs3_unmount(struct pfs3_volume *vol)
{
    if (!vol) return;

    /* Sync before unmount */
    if (!vol->readonly) {
        pfs3_update_disk(vol);
    }

    /* Free cache */
    struct pfs3_cached_block *blk = vol->cache_head;
    while (blk) {
        struct pfs3_cached_block *next = blk->next;
        free(blk->data);
        free(blk);
        blk = next;
    }

    /* Free allocation data */
    free(vol->alloc.reserved_tobefreed);

    if (vol->fd >= 0) {
        close(vol->fd);
    }

    free(vol->rootblock_data);
    free(vol->rblkext_data);
    free(vol);
}

/*
 * RDB partition scanning
 */

/* Check if dostype is a PFS3 filesystem */
static int is_pfs3_dostype(uint32_t dostype)
{
    return dostype == ID_PFS_DISK ||      /* PFS\1 */
           dostype == ID_PFS2_DISK ||     /* PFS\2 */
           dostype == 0x50465303 ||       /* PFS\3 */
           dostype == ID_MUAF_DISK ||
           dostype == ID_MUPFS_DISK;
}

/*
 * Scan disk for RDB partitions
 * Returns 0 on success, -1 on error
 * Caller must free returned partitions with pfs3_free_partitions()
 */
int pfs3_scan_partitions(const char *device, struct pfs3_partition_info **partitions, int *count)
{
    *partitions = NULL;
    *count = 0;

    int fd = open(device, O_RDONLY);
    if (fd < 0) {
        return -1;
    }

    /* RDB can be in blocks 0-15, search for it */
    uint8_t block[512];
    struct pfs3_rdb *rdb = NULL;

    for (int i = 0; i < 16; i++) {
        if (pread(fd, block, 512, i * 512) != 512) {
            continue;
        }
        uint32_t id = pfs3_be32(*(uint32_t *)block);
        if (id == ID_RDSK) {
            rdb = (struct pfs3_rdb *)block;
            break;
        }
    }

    if (!rdb) {
        close(fd);
        return -1;  /* No RDB found */
    }

    uint32_t blockbytes = pfs3_be32(rdb->blockbytes);
    if (blockbytes == 0) blockbytes = 512;

    /* Count partitions first */
    uint32_t part_block = pfs3_be32(rdb->partitionptr);
    int num_parts = 0;

    while (part_block != 0xFFFFFFFF && part_block != 0 && num_parts < 256) {
        uint8_t partbuf[512];
        if (pread(fd, partbuf, 512, (uint64_t)part_block * blockbytes) != 512) {
            break;
        }
        struct pfs3_partition *part = (struct pfs3_partition *)partbuf;
        if (pfs3_be32(part->id) != ID_PART) {
            break;
        }
        num_parts++;
        part_block = pfs3_be32(part->next);
    }

    if (num_parts == 0) {
        close(fd);
        return 0;  /* No partitions */
    }

    /* Allocate partition info array */
    *partitions = calloc(num_parts, sizeof(struct pfs3_partition_info));
    if (!*partitions) {
        close(fd);
        return -1;
    }

    /* Read partition info */
    part_block = pfs3_be32(rdb->partitionptr);
    int idx = 0;

    while (part_block != 0xFFFFFFFF && part_block != 0 && idx < num_parts) {
        uint8_t partbuf[512];
        if (pread(fd, partbuf, 512, (uint64_t)part_block * blockbytes) != 512) {
            break;
        }
        struct pfs3_partition *part = (struct pfs3_partition *)partbuf;
        if (pfs3_be32(part->id) != ID_PART) {
            break;
        }

        struct pfs3_partition_info *info = &(*partitions)[idx];

        /* Copy name */
        uint8_t namelen = part->namelen;
        if (namelen > 31) namelen = 31;
        memcpy(info->name, part->name, namelen);
        info->name[namelen] = '\0';

        /* Get geometry from DosEnvec */
        info->surfaces = pfs3_be32(part->de_surfaces);
        info->sectors = pfs3_be32(part->de_blockspertrack);
        info->lowcyl = pfs3_be32(part->de_lowcyl);
        info->highcyl = pfs3_be32(part->de_highcyl);
        info->dostype = pfs3_be32(part->de_dostype);

        /* Block size: de_sizeblock is in longwords (4 bytes) */
        uint32_t sizeblock = pfs3_be32(part->de_sizeblock);
        info->blocksize = sizeblock * 4;
        if (info->blocksize == 0) info->blocksize = 512;

        /* Calculate offset and size */
        uint64_t cylblocks = (uint64_t)info->surfaces * info->sectors;
        info->offset = (uint64_t)info->lowcyl * cylblocks * info->blocksize;
        info->size = (uint64_t)(info->highcyl - info->lowcyl + 1) * cylblocks * info->blocksize;

        info->is_pfs3 = is_pfs3_dostype(info->dostype);

        idx++;
        part_block = pfs3_be32(part->next);
    }

    *count = idx;
    close(fd);
    return 0;
}

void pfs3_free_partitions(struct pfs3_partition_info *partitions)
{
    free(partitions);
}

/*
 * Get partition offset by number (0-indexed)
 * Returns 0 on success, -1 on error
 */
int pfs3_get_partition_offset(const char *device, int partition_num, uint64_t *offset)
{
    struct pfs3_partition_info *partitions = NULL;
    int count = 0;

    if (pfs3_scan_partitions(device, &partitions, &count) != 0) {
        return -1;
    }

    if (partition_num < 0 || partition_num >= count) {
        pfs3_free_partitions(partitions);
        return -1;
    }

    *offset = partitions[partition_num].offset;
    pfs3_free_partitions(partitions);
    return 0;
}
