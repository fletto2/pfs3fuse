/*
 * PFS3 Filesystem Structures for Linux FUSE
 *
 * Based on the original Amiga PFS3 source code.
 * All structures use big-endian byte order.
 */

#ifndef PFS3_H
#define PFS3_H

#include <stdint.h>
#include <stdbool.h>
#include <sys/types.h>

/* Ensure structures are packed as on Amiga (2-byte alignment) */
#pragma pack(push, 2)

/*
 * Disk Type Identifiers
 */
#define ID_PFS_DISK     0x50465301  /* 'PFS\1' */
#define ID_PFS2_DISK    0x50465302  /* 'PFS\2' */
#define ID_BUSY         0x42555359  /* 'BUSY' */
#define ID_MUAF_DISK    0x6D754146  /* 'muAF' */
#define ID_MUPFS_DISK   0x6D755046  /* 'muPF' */
#define ID_AFS_DISK     0x41465301  /* 'AFS\1' */

/*
 * RDB (Rigid Disk Block) Identifiers
 */
#define ID_RDSK         0x5244534B  /* 'RDSK' - Rigid disk block */
#define ID_PART         0x50415254  /* 'PART' - Partition block */

/*
 * Block Type IDs
 */
#define DBLKID      0x4442  /* 'DB' - Directory block */
#define ABLKID      0x4142  /* 'AB' - Anode block */
#define IBLKID      0x4942  /* 'IB' - Index block */
#define BMBLKID     0x424D  /* 'BM' - Bitmap block */
#define BMIBLKID    0x4D49  /* 'MI' - Bitmap index block */
#define DELDIRID    0x4444  /* 'DD' - Delete directory */
#define EXTENSIONID 0x4558  /* 'EX' - Root block extension */
#define SBLKID      0x5342  /* 'SB' - Super block */

/*
 * Root Block Options Flags
 */
#define MODE_HARDDISK       0x0001
#define MODE_SPLITTED_ANODES 0x0002
#define MODE_DIR_EXTENSION  0x0004
#define MODE_DELDIR         0x0008
#define MODE_SIZEFIELD      0x0010
#define MODE_EXTENSION      0x0020
#define MODE_DATESTAMP      0x0040
#define MODE_SUPERINDEX     0x0080
#define MODE_SUPERDELDIR    0x0100
#define MODE_EXTROVING      0x0200
#define MODE_LONGFN         0x0400
#define MODE_LARGEFILE      0x0800
#define MODE_STORED_GEOM    0x1000

/*
 * Directory Entry Types
 */
#define ST_FILE         (-3)
#define ST_LINKFILE     (-4)
#define ST_ROOT         1
#define ST_USERDIR      2
#define ST_SOFTLINK     3
#define ST_LINKDIR      4
#define ST_ROLLOVERFILE (-16)

/*
 * Predefined Anode Numbers
 */
#define ANODE_EOF           0
#define ANODE_RESERVED_1    1
#define ANODE_RESERVED_2    2
#define ANODE_RESERVED_3    3
#define ANODE_BADBLOCKS     4
#define ANODE_ROOTDIR       5
#define ANODE_USERFIRST     6

/*
 * Limits and constants
 */
#define MAXSMALLBITMAPINDEX 4
#define MAXBITMAPINDEX      103
#define MAXSUPER            15
#define MAXSMALLINDEXNR     98
#define FNSIZE              108
#define DNSIZE              32
#define CMSIZE              80
#define MAX_ENTRYSIZE       (sizeof(struct pfs3_direntry) + FNSIZE + CMSIZE + 34)

#define TBF_CACHE_SIZE      256     /* To-be-freed cache size */
#define RTBF_CACHE_SIZE     512     /* Reserved to-be-freed cache size */
#define RESFREE_THRESHOLD   10      /* Minimum reserved blocks to keep */

/*
 * Boot Block (512 bytes minimum)
 */
struct pfs3_bootblock {
    uint32_t disktype;
    uint8_t  reserved[508];
};

/*
 * Root Block
 */
struct pfs3_rootblock {
    uint32_t disktype;          /* 'PFS\1' or 'PFS\2' */
    uint32_t options;           /* Feature flags */
    uint32_t datestamp;         /* Transaction counter */
    uint16_t creationday;       /* Days since Jan 1, 1978 */
    uint16_t creationminute;    /* Minutes past midnight */
    uint16_t creationtick;      /* Ticks past minute (50/sec) */
    uint16_t protection;        /* Volume protection bits */
    uint8_t  diskname[32];      /* Pascal string */
    uint32_t lastreserved;      /* Last reserved block number */
    uint32_t firstreserved;     /* First reserved block number */
    uint32_t reserved_free;     /* Free reserved blocks */
    uint16_t reserved_blksize;  /* Reserved block size */
    uint16_t rblkcluster;       /* Sectors in rootblock */
    uint32_t blocksfree;        /* Free data blocks */
    uint32_t alwaysfree;        /* Minimum free blocks */
    uint32_t roving_ptr;        /* Roving allocation pointer */
    uint32_t deldir;            /* Delete directory (old) */
    uint32_t disksize;          /* Disk size in sectors */
    uint32_t extension;         /* Root block extension */
    uint32_t not_used;
    /* Index arrays follow - accessed separately */
};

/*
 * Postponed Operation
 */
struct pfs3_postponed_op {
    uint32_t operation_id;
    uint32_t argument1;
    uint32_t argument2;
    uint32_t argument3;
};

/*
 * Root Block Extension
 */
struct pfs3_rootblockextension {
    uint16_t id;                    /* 'EX' */
    uint16_t not_used_1;
    uint32_t ext_options;
    uint32_t datestamp;
    uint32_t pfs2version;
    uint16_t root_date[3];          /* Days, mins, ticks */
    uint16_t volume_date[3];
    struct pfs3_postponed_op tobedone;
    uint32_t reserved_roving;
    uint16_t rovingbit;
    uint16_t curranseqnr;
    uint16_t deldirroving;
    uint16_t deldirsize;
    uint16_t fnsize;
    uint16_t not_used_2[3];
    uint32_t superindex[16];        /* Super index blocks */
    uint16_t dd_uid;
    uint16_t dd_gid;
    uint32_t dd_protection;
    uint16_t dd_creationday;
    uint16_t dd_creationminute;
    uint16_t dd_creationtick;
    uint16_t not_used_3;
    uint32_t deldir[32];            /* Delete dir blocks */
    uint32_t dosenvec[17];
};

/*
 * Bitmap Block Header
 */
struct pfs3_bitmapblock {
    uint16_t id;                /* 'BM' */
    uint16_t not_used;
    uint32_t datestamp;
    uint32_t seqnr;
    /* uint32_t bitmap[0]; - follows */
};

/*
 * Index Block Header
 */
struct pfs3_indexblock {
    uint16_t id;                /* 'IB', 'MI', or 'SB' */
    uint16_t not_used;
    uint32_t datestamp;
    uint32_t seqnr;
    /* int32_t index[0]; - follows */
};

/*
 * Anode Structure
 */
struct pfs3_anode {
    uint32_t clustersize;       /* Number of contiguous blocks */
    uint32_t blocknr;           /* Starting block number */
    uint32_t next;              /* Next anode number (0 = end) */
};

/*
 * Anode Block Header
 */
struct pfs3_anodeblock {
    uint16_t id;                /* 'AB' */
    uint16_t not_used;
    uint32_t datestamp;
    uint32_t seqnr;
    uint32_t not_used_2;
    /* struct pfs3_anode nodes[0]; - follows */
};

/*
 * Directory Block Header
 */
struct pfs3_dirblock {
    uint16_t id;                /* 'DB' */
    uint16_t not_used;
    uint32_t datestamp;
    uint16_t not_used_2[2];
    uint32_t anodenr;           /* Anode of this directory */
    uint32_t parent;            /* Parent directory anode */
    /* uint8_t entries[0]; - follows */
};

/*
 * Directory Entry (variable length)
 */
struct pfs3_direntry {
    uint8_t  next;              /* Offset to next entry */
    int8_t   type;              /* Entry type */
    uint32_t anode;             /* Anode number */
    uint32_t fsize;             /* File size (low 32 bits) */
    uint16_t creationday;
    uint16_t creationminute;
    uint16_t creationtick;
    uint8_t  protection;        /* Protection bits */
    uint8_t  nlength;           /* Filename length */
    /* char name[nlength]; - follows */
    /* uint8_t commentlen; - follows name */
    /* char comment[commentlen]; - follows commentlen */
    /* struct pfs3_extrafields; - follows if MODE_DIR_EXTENSION */
};

/*
 * Extra Fields (directory extension)
 */
struct pfs3_extrafields {
    uint32_t link;              /* Link anode number */
    uint16_t uid;               /* User ID */
    uint16_t gid;               /* Group ID */
    uint32_t prot;              /* Extended protection */
    uint32_t virtualsize;       /* Rollover virtual size */
    uint32_t rollpointer;       /* Rollover pointer */
    uint16_t fsizex;            /* File size bits 32-47 */
};

/*
 * Delete Directory Entry
 */
struct pfs3_deldirentry {
    uint32_t anodenr;
    uint32_t fsize;
    uint16_t creationday;
    uint16_t creationminute;
    uint16_t creationtick;
    uint8_t  filename[16];
    uint16_t fsizex;
};

/*
 * Delete Directory Block Header
 */
struct pfs3_deldirblock {
    uint16_t id;                /* 'DD' */
    uint16_t not_used;
    uint32_t datestamp;
    uint32_t seqnr;
    uint16_t not_used_2[2];
    uint16_t not_used_3;
    uint16_t uid;
    uint16_t gid;
    uint32_t protection;
    uint16_t creationday;
    uint16_t creationminute;
    uint16_t creationtick;
    /* struct pfs3_deldirentry entries[0]; - follows */
};

/*
 * RDB Rigid Disk Block (simplified - only fields we need)
 */
struct pfs3_rdb {
    uint32_t id;                /* 'RDSK' */
    uint32_t summedlongs;       /* Size of block in longwords */
    int32_t  chksum;            /* Checksum */
    uint32_t hostid;            /* Host ID */
    uint32_t blockbytes;        /* Block size in bytes */
    uint32_t flags;
    uint32_t badblockptr;       /* Bad block list */
    uint32_t partitionptr;      /* First partition block */
    uint32_t filesysheaderptr;
    uint32_t driveinitcode;
    uint32_t reserved1[6];
    uint32_t cylinders;         /* Number of cylinders */
    uint32_t sectors;           /* Sectors per track */
    uint32_t heads;             /* Heads (surfaces) */
    uint32_t interleave;
    uint32_t park;
    uint32_t reserved2[3];
    uint32_t writeprecomp;
    uint32_t reducedwrite;
    uint32_t steprate;
    uint32_t reserved3[5];
    uint32_t rdbblocklo;        /* First block for RDB */
    uint32_t rdbblockhi;        /* Last block for RDB */
    uint32_t locyl;             /* First usable cylinder */
    uint32_t hicyl;             /* Last usable cylinder */
    uint32_t cylblocks;         /* Blocks per cylinder */
    uint32_t autoparkseconds;
    uint32_t highrdskblock;
    uint32_t reserved4;
    char     diskvendor[8];
    char     diskproduct[16];
    char     diskrevision[4];
    char     controllervendor[8];
    char     controllerproduct[16];
    char     controllerrevision[4];
    uint32_t reserved5[10];
};

/*
 * RDB Partition Block
 */
struct pfs3_partition {
    uint32_t id;                /* 'PART' */
    uint32_t summedlongs;
    int32_t  chksum;
    uint32_t hostid;
    uint32_t next;              /* Next partition block (0xFFFFFFFF = end) */
    uint32_t flags;
    uint32_t reserved1[2];
    uint32_t devflags;
    uint8_t  namelen;           /* Drive name length */
    char     name[31];          /* Drive name (e.g., "DH0") */
    uint32_t reserved2[15];
    /* DosEnvec */
    uint32_t de_tablesize;      /* Size of following data in longwords */
    uint32_t de_sizeblock;      /* Block size in longwords (128 = 512 bytes) */
    uint32_t de_secorg;         /* Not used */
    uint32_t de_surfaces;       /* Heads (surfaces) */
    uint32_t de_sectorperblk;   /* UNUSED */
    uint32_t de_blockspertrack; /* Sectors per track */
    uint32_t de_reserved;       /* Reserved blocks at start */
    uint32_t de_prealloc;       /* Reserved blocks at end */
    uint32_t de_interleave;     /* Not used */
    uint32_t de_lowcyl;         /* Starting cylinder */
    uint32_t de_highcyl;        /* Ending cylinder */
    uint32_t de_numbuffers;
    uint32_t de_bufmemtype;
    uint32_t de_maxtransfer;
    uint32_t de_mask;
    int32_t  de_bootpri;
    uint32_t de_dostype;        /* Filesystem type (PFS\1, PFS\2, DOS\3, etc) */
    uint32_t de_baud;
    uint32_t de_control;
    uint32_t de_bootblocks;
};

#pragma pack(pop)

/*
 * Partition info (runtime structure, not packed)
 */
struct pfs3_partition_info {
    char     name[32];          /* Partition name (e.g., "DH0") */
    uint64_t offset;            /* Byte offset from start of disk */
    uint64_t size;              /* Size in bytes */
    uint32_t dostype;           /* Filesystem type */
    uint32_t lowcyl;
    uint32_t highcyl;
    uint32_t surfaces;
    uint32_t sectors;
    uint32_t blocksize;         /* Block size in bytes */
    int      is_pfs3;           /* Non-zero if PFS3 filesystem */
};

/*
 * Runtime structures (not on disk)
 */

/* Cached block types */
enum pfs3_block_type {
    BLK_UNKNOWN = 0,
    BLK_DIR,
    BLK_ANODE,
    BLK_INDEX,
    BLK_BITMAP,
    BLK_BMINDEX,
    BLK_SUPER,
    BLK_DELDIR,
    BLK_RBLKEXT
};

/* Cached block structure */
struct pfs3_cached_block {
    struct pfs3_cached_block *next;
    struct pfs3_cached_block *prev;
    uint32_t blocknr;           /* Current block number */
    uint32_t oldblocknr;        /* Old block number (for atomic update) */
    enum pfs3_block_type type;
    bool     dirty;
    bool     locked;
    uint8_t  *data;             /* Block data */
};

/* Cached anode information */
struct pfs3_canode {
    uint32_t clustersize;
    uint32_t blocknr;
    uint32_t next;
    uint32_t nr;                /* The anode number itself */
};

/* Anode chain node */
struct pfs3_anodechain_node {
    struct pfs3_anodechain_node *next;
    struct pfs3_canode an;
};

/* Anode chain */
struct pfs3_anodechain {
    struct pfs3_anodechain_node head;
};

/* File/directory info */
struct pfs3_fileinfo {
    uint32_t anode;
    int8_t   type;
    uint64_t size;
    uint32_t protection;
    uint16_t uid;
    uint16_t gid;
    time_t   mtime;
    char     name[FNSIZE + 1];
    char     comment[CMSIZE + 1];
    /* For directory entry modification */
    uint32_t dir_anode;         /* Parent directory anode */
    uint32_t dir_block;         /* Directory block containing entry */
    uint32_t entry_offset;      /* Offset within block */
};

/* Allocation data */
struct pfs3_alloc_data {
    uint32_t blocks_free;           /* Free data blocks */
    uint32_t reserved_free;         /* Free reserved blocks */
    uint32_t roving_ptr;            /* Bitmap allocation roving pointer */
    uint16_t rovingbit;             /* Bit position in roving field */
    uint32_t res_roving;            /* Reserved block roving pointer */
    uint32_t bitmap_start;          /* First data block number */
    uint32_t num_bitmap_blocks;     /* Number of bitmap blocks */

    /* To-be-freed caches */
    uint32_t tobefreed[TBF_CACHE_SIZE][2];  /* [blocknr, size] pairs */
    uint32_t tobefreed_index;
    uint32_t *reserved_tobefreed;
    uint32_t rtbf_size;
    uint32_t rtbf_index;
};

/*
 * PFS3 volume context
 */
struct pfs3_volume {
    int      fd;                    /* File descriptor */
    uint64_t disk_size;             /* Total disk size in bytes */
    uint64_t partition_start;       /* Partition offset in bytes */
    uint32_t block_size;            /* Logical block size */
    uint32_t block_shift;           /* log2(block_size) */
    uint32_t reserved_blksize;      /* Reserved block size */
    uint32_t first_block;           /* First partition block */
    uint32_t num_blocks;            /* Total blocks in partition */

    /* Root block info */
    uint32_t options;
    uint32_t first_reserved;
    uint32_t last_reserved;
    uint32_t data_start;            /* First data block */
    uint32_t extension_block;       /* Root block extension */

    /* Calculated values */
    uint32_t anodes_per_block;
    uint32_t indexes_per_block;
    uint32_t longs_per_bmb;
    uint32_t num_reserved;          /* Total reserved blocks */
    uint32_t res_cluster;           /* Reserved block cluster size */

    /* Flags */
    bool     supermode;
    bool     longfn;
    bool     largefile;
    bool     dir_extension;
    bool     readonly;
    bool     dirty;                 /* Volume has uncommitted changes */

    /* Cached data */
    uint8_t  *rootblock_data;       /* Full rootblock with bitmap */
    size_t   rootblock_size;        /* Total rootblock size */
    struct pfs3_rootblockextension *rblkext;
    uint8_t  *rblkext_data;         /* Full rblkext block */

    /* Block cache (LRU list) */
    struct pfs3_cached_block *cache_head;
    struct pfs3_cached_block *cache_tail;
    uint32_t cache_count;
    uint32_t cache_max;

    /* Allocation data */
    struct pfs3_alloc_data alloc;

    /* Anode allocation roving */
    uint16_t curr_anode_seqnr;

    /* Volume name */
    char     name[DNSIZE + 1];
};

/*
 * Byte swapping utilities
 */
#if __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
static inline uint16_t pfs3_be16(uint16_t x) {
    return __builtin_bswap16(x);
}
static inline uint32_t pfs3_be32(uint32_t x) {
    return __builtin_bswap32(x);
}
static inline uint64_t pfs3_be64(uint64_t x) {
    return __builtin_bswap64(x);
}
#else
static inline uint16_t pfs3_be16(uint16_t x) { return x; }
static inline uint32_t pfs3_be32(uint32_t x) { return x; }
static inline uint64_t pfs3_be64(uint64_t x) { return x; }
#endif

/*
 * Function prototypes
 */

/* Volume operations */
struct pfs3_volume *pfs3_mount(const char *device, uint64_t offset, bool readonly);
void pfs3_unmount(struct pfs3_volume *vol);
int pfs3_sync(struct pfs3_volume *vol);

/* Block I/O */
int pfs3_read_block(struct pfs3_volume *vol, uint32_t blocknr, void *buf, uint32_t size);
int pfs3_write_block(struct pfs3_volume *vol, uint32_t blocknr, const void *buf, uint32_t size);
int pfs3_read_reserved_block(struct pfs3_volume *vol, uint32_t blocknr, void *buf);
int pfs3_write_reserved_block(struct pfs3_volume *vol, uint32_t blocknr, const void *buf);

/* Block cache operations */
struct pfs3_cached_block *pfs3_get_block(struct pfs3_volume *vol, uint32_t blocknr,
                                          enum pfs3_block_type type);
void pfs3_mark_dirty(struct pfs3_volume *vol, struct pfs3_cached_block *blk);
void pfs3_release_block(struct pfs3_cached_block *blk);
int pfs3_flush_cache(struct pfs3_volume *vol);

/* Anode operations */
int pfs3_get_anode(struct pfs3_volume *vol, uint32_t anodenr, struct pfs3_canode *anode);
int pfs3_save_anode(struct pfs3_volume *vol, const struct pfs3_canode *anode);
uint32_t pfs3_alloc_anode(struct pfs3_volume *vol, uint32_t connect_anode);
int pfs3_free_anode(struct pfs3_volume *vol, uint32_t anodenr);
struct pfs3_anodechain *pfs3_get_anodechain(struct pfs3_volume *vol, uint32_t anodenr);
void pfs3_free_anodechain(struct pfs3_anodechain *chain);

/* Block allocation */
int pfs3_alloc_blocks(struct pfs3_volume *vol, struct pfs3_anodechain *chain, uint32_t count);
int pfs3_free_blocks(struct pfs3_volume *vol, struct pfs3_anodechain *chain, uint32_t count);
uint32_t pfs3_alloc_reserved_block(struct pfs3_volume *vol);
void pfs3_free_reserved_block(struct pfs3_volume *vol, uint32_t blocknr);

/* Directory operations - read */
int pfs3_readdir(struct pfs3_volume *vol, uint32_t dir_anode,
                 int (*callback)(const struct pfs3_fileinfo *info, void *data),
                 void *data);
int pfs3_lookup(struct pfs3_volume *vol, uint32_t dir_anode, const char *name,
                struct pfs3_fileinfo *info);

/* Directory operations - write */
int pfs3_create_entry(struct pfs3_volume *vol, uint32_t dir_anode, const char *name,
                      int8_t type, uint32_t *new_anode);
int pfs3_remove_entry(struct pfs3_volume *vol, uint32_t dir_anode, const char *name);
int pfs3_rename_entry(struct pfs3_volume *vol, uint32_t old_dir, const char *old_name,
                      uint32_t new_dir, const char *new_name);
int pfs3_update_entry(struct pfs3_volume *vol, const struct pfs3_fileinfo *info);

/* File operations - read */
ssize_t pfs3_read_file(struct pfs3_volume *vol, uint32_t file_anode,
                       uint64_t file_size, void *buf, size_t size, off_t offset);

/* File operations - write */
ssize_t pfs3_write_file(struct pfs3_volume *vol, uint32_t file_anode,
                        uint64_t *file_size, const void *buf, size_t size, off_t offset);
int pfs3_truncate_file(struct pfs3_volume *vol, uint32_t file_anode, uint64_t *file_size,
                       off_t new_size);
int pfs3_set_file_size(struct pfs3_volume *vol, struct pfs3_fileinfo *info, uint64_t new_size);

/* Index operations */
uint32_t pfs3_get_index_block(struct pfs3_volume *vol, uint32_t seqnr);
uint32_t pfs3_get_anode_block(struct pfs3_volume *vol, uint32_t seqnr);
uint32_t pfs3_get_bitmap_index(struct pfs3_volume *vol, uint32_t seqnr);
int pfs3_set_index_block(struct pfs3_volume *vol, uint32_t seqnr, uint32_t blocknr);

/* Bitmap operations */
int pfs3_get_bitmap_block(struct pfs3_volume *vol, uint32_t seqnr, uint8_t **data);
int pfs3_mark_bitmap_dirty(struct pfs3_volume *vol, uint32_t seqnr);

/* Time conversion */
time_t pfs3_amiga_to_unix_time(uint16_t days, uint16_t mins, uint16_t ticks);
void pfs3_unix_to_amiga_time(time_t t, uint16_t *days, uint16_t *mins, uint16_t *ticks);

/* Update mechanism */
int pfs3_update_disk(struct pfs3_volume *vol);
void pfs3_update_freelist(struct pfs3_volume *vol);

/* RDB partition scanning */
int pfs3_scan_partitions(const char *device, struct pfs3_partition_info **partitions, int *count);
void pfs3_free_partitions(struct pfs3_partition_info *partitions);
int pfs3_get_partition_offset(const char *device, int partition_num, uint64_t *offset);

#endif /* PFS3_H */
