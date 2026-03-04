#!/usr/bin/env python3
"""
Simple PFS3 filesystem formatter for testing.
Creates a minimal PFS3 filesystem on a raw image file.
"""
import struct
import sys
import os

# PFS3 Constants
BOOTBLOCK = 0
ROOTBLOCK = 2

# Special anode numbers
ANODE_EOF = 0
ANODE_BADBLOCKS = 4
ANODE_ROOTDIR = 5

DTYPE_VOLUME = 8

# Block IDs (big-endian ASCII)
DBLK_ID = 0x44424c4b  # 'DBLK'
ABLK_ID = 0x41424c4b  # 'ABLK'
IBLK_ID = 0x49424c4b  # 'IBLK'
BMBLK_ID = 0x424d424b  # 'BMBLK'
BMIBLK_ID = 0x424d4942  # 'BMIB'

# Disk type
PFS1_ID = 0x50465301  # 'PFS\1'


def be32(val):
    """Pack as big-endian 32-bit"""
    return struct.pack('>I', val & 0xffffffff)


def be16(val):
    """Pack as big-endian 16-bit"""
    return struct.pack('>H', val & 0xffff)


def format_pfs3(filename, blocksize=512):
    """Format a file as PFS3 filesystem"""

    filesize = os.path.getsize(filename)
    total_blocks = filesize // blocksize

    # Reserved area calculations
    # Reserved blocks use 1024 byte blocks (2 sectors for 512-byte blocksize)
    reserved_blksize = 1024
    sectors_per_resblock = reserved_blksize // blocksize

    # Calculate reserved area size
    # Use about 5% of disk for reserved area, minimum 32 blocks
    reserved_blocks = max(32, total_blocks // 20 // sectors_per_resblock)
    reserved_end = reserved_blocks * sectors_per_resblock

    # Data area
    data_start = reserved_end
    data_blocks = total_blocks - data_start

    # Calculate reserved layout (in sectors):
    # 0-1: Boot block
    # 2-3: Root block
    # 4-5: Anode index block (IBLK)
    # 6-7: Bitmap index block (BMIB)
    # 8-9: Anode block 0 (ABLK)
    # 10-11: Bitmap block 0 (BMBLK)
    ANODE_INDEX_SECTOR = 4
    BITMAP_INDEX_SECTOR = 6
    ANODE_BLOCK_SECTOR = 8
    BITMAP_BLOCK_SECTOR = 10
    FIRST_FREE_RESERVED = 12

    print(f"Image size: {filesize} bytes ({total_blocks} blocks)")
    print(f"Block size: {blocksize}")
    print(f"Reserved blocks: {reserved_blocks} ({reserved_end} sectors)")
    print(f"Data blocks: {data_blocks}")
    print(f"Data starts at sector: {data_start}")

    with open(filename, 'r+b') as f:
        # Boot block (first 2 sectors) - contains disktype signature
        f.seek(0)
        bootblock = bytearray(blocksize * 2)
        bootblock[0:4] = be32(PFS1_ID)  # Disktype signature
        f.write(bootblock)

        # --- Root Block (block 2-3, 1024 bytes) ---
        f.seek(ROOTBLOCK * blocksize)
        rootblock = bytearray(reserved_blksize)

        # disktype at offset 0
        rootblock[0:4] = be32(PFS1_ID)

        # options at offset 4 (no special modes)
        rootblock[4:8] = be32(0)

        # datestamp at offset 8
        rootblock[8:12] = be32(1)

        # creationday at offset 12 (days since 1978-01-01)
        rootblock[12:14] = be16(16801)

        # creationminute at offset 14
        rootblock[14:16] = be16(720)  # noon

        # creationtick at offset 16
        rootblock[16:18] = be16(0)

        # protection at offset 18
        rootblock[18:20] = be16(0)

        # diskname at offset 20 (BSTR: length byte + name)
        diskname = b"TestVolume"
        rootblock[20] = len(diskname)
        rootblock[21:21+len(diskname)] = diskname

        # After diskname (at offset 52 for 31-byte max name + 1 length byte)
        offset = 52

        # lastreserved at offset 52
        rootblock[offset:offset+4] = be32(reserved_end - 1)
        offset += 4

        # firstreserved at offset 56
        rootblock[offset:offset+4] = be32(FIRST_FREE_RESERVED)
        offset += 4

        # reserved_free at offset 60
        # Free = total reserved sectors - boot(2) - root(2) - anodeindex(2) - bmindex(2) - anode(2) - bitmap(2)
        free_reserved = (reserved_end - FIRST_FREE_RESERVED) // sectors_per_resblock
        rootblock[offset:offset+4] = be32(free_reserved)
        offset += 4

        # reserved_blksize at offset 64
        rootblock[offset:offset+2] = be16(reserved_blksize)
        offset += 2

        # rblkcluster at offset 66
        rootblock[offset:offset+2] = be16(sectors_per_resblock)
        offset += 2

        # blocksfree at offset 68
        rootblock[offset:offset+4] = be32(data_blocks - 1)  # One for root dir
        offset += 4

        # alwaysfree at offset 72
        rootblock[offset:offset+4] = be32(0)
        offset += 4

        # roving_ptr at offset 76 (bitmap long index, not block number)
        rootblock[offset:offset+4] = be32(0)
        offset += 4

        # deldir at offset 80
        rootblock[offset:offset+4] = be32(0)
        offset += 4

        # disk_size at offset 84
        rootblock[offset:offset+4] = be32(total_blocks)
        offset += 4

        # extension at offset 88 (0 = no extension)
        rootblock[offset:offset+4] = be32(0)
        offset += 4

        # not_used at offset 92
        rootblock[offset:offset+4] = be32(0)
        offset += 4  # Now at offset 96 - start of idx union

        # --- idx.small.bitmapindex[5] at offset 96-115 ---
        # First entry points to bitmap index block
        rootblock[offset:offset+4] = be32(BITMAP_INDEX_SECTOR)
        offset += 4
        # Remaining 4 entries are 0
        rootblock[offset:offset+16] = b'\x00' * 16
        offset += 16  # Now at offset 116

        # --- idx.small.indexblocks[99] at offset 116-511 ---
        # In small mode, entries directly contain anode block sector numbers
        # First entry points directly to anode block 0
        rootblock[offset:offset+4] = be32(ANODE_BLOCK_SECTOR)
        offset += 4
        # Remaining entries are 0 (no additional anode blocks yet)

        f.write(rootblock)

        # --- Anode Index Block (IBLK at sector 4-5) ---
        f.seek(ANODE_INDEX_SECTOR * blocksize)
        iblock = bytearray(reserved_blksize)

        # ID
        iblock[0:2] = be16(IBLK_ID >> 16)
        iblock[2:4] = be16(IBLK_ID & 0xffff)

        # datestamp
        iblock[4:8] = be32(1)

        # seqnr
        iblock[8:12] = be32(0)

        # Index entries start at offset 12 (no not_used_2 in indexblock)
        # First entry points to anode block 0
        iblock[12:16] = be32(ANODE_BLOCK_SECTOR)

        f.write(iblock)

        # --- Bitmap Index Block (BMIB at sector 6-7) ---
        f.seek(BITMAP_INDEX_SECTOR * blocksize)
        bmiblock = bytearray(reserved_blksize)

        # ID
        bmiblock[0:2] = be16(BMIBLK_ID >> 16)
        bmiblock[2:4] = be16(BMIBLK_ID & 0xffff)

        # datestamp
        bmiblock[4:8] = be32(1)

        # seqnr
        bmiblock[8:12] = be32(0)

        # Index entries start at offset 12 (different from IBLK!)
        # First entry points to bitmap block 0
        bmiblock[12:16] = be32(BITMAP_BLOCK_SECTOR)

        f.write(bmiblock)

        # --- Anode Block 0 (ABLK at sector 8-9) ---
        f.seek(ANODE_BLOCK_SECTOR * blocksize)
        anodeblock = bytearray(reserved_blksize)

        # ID
        anodeblock[0:2] = be16(ABLK_ID >> 16)
        anodeblock[2:4] = be16(ABLK_ID & 0xffff)

        # datestamp
        anodeblock[4:8] = be32(1)

        # seqnr (anode sequence number for this block)
        anodeblock[8:12] = be32(0)

        # not_used
        anodeblock[12:14] = be16(0)

        # not_used2
        anodeblock[14:16] = be16(0)

        # Anodes start at offset 16 (after 16-byte header)
        # Each anode is 12 bytes: clustersize(4), blocknr(4), next(4)
        anode_offset = 16
        ANODE_SIZE = 12

        # Anodes 0-4: reserved (mark with blocknr=0, NOT 0xffffffff which means free)
        for anode_num in range(5):
            anodeblock[anode_offset:anode_offset+4] = be32(0)  # clustersize
            anodeblock[anode_offset+4:anode_offset+8] = be32(0)  # blocknr = 0 means reserved/used
            anodeblock[anode_offset+8:anode_offset+12] = be32(0)  # next
            anode_offset += ANODE_SIZE

        # Anode 5: root directory - points to first data block
        anodeblock[anode_offset:anode_offset+4] = be32(1)  # clustersize = 1 block
        anodeblock[anode_offset+4:anode_offset+8] = be32(data_start)  # First data block
        anodeblock[anode_offset+8:anode_offset+12] = be32(0)  # next = 0 (end of chain)
        anode_offset += ANODE_SIZE

        # Remaining anodes 6+: mark as free (blocknr = 0xffffffff)
        anodes_per_block = (reserved_blksize - 16) // ANODE_SIZE  # 84 for 1024-byte blocks
        for anode_num in range(6, anodes_per_block):
            anodeblock[anode_offset:anode_offset+4] = be32(0)  # clustersize
            anodeblock[anode_offset+4:anode_offset+8] = be32(0xffffffff)  # blocknr = free
            anodeblock[anode_offset+8:anode_offset+12] = be32(0)  # next
            anode_offset += ANODE_SIZE

        f.write(anodeblock)

        # --- Bitmap Block 0 (BMBLK at sector 10-11) ---
        f.seek(BITMAP_BLOCK_SECTOR * blocksize)
        bmblock = bytearray(reserved_blksize)

        # ID
        bmblock[0:2] = be16(BMBLK_ID >> 16)
        bmblock[2:4] = be16(BMBLK_ID & 0xffff)

        # datestamp
        bmblock[4:8] = be32(1)

        # seqnr
        bmblock[8:12] = be32(0)

        # Bitmap data starts at offset 12
        # Each bit represents a block: 1 = free, 0 = used
        bitmap_offset = 12
        bitmap_bytes = reserved_blksize - 12

        # Set all blocks as free first
        for i in range(bitmap_offset, reserved_blksize):
            bmblock[i] = 0xff

        # Mark first data block as used (for root directory)
        # Block 0 in data area corresponds to MSB of first byte (big-endian)
        # 0x7f = 0b01111111 -> MSB=0 (used), rest=1 (free)
        bmblock[bitmap_offset] = 0x7f

        # Calculate how many bits we can use
        bits_available = bitmap_bytes * 8

        # Mark blocks past end of data area as used
        if data_blocks < bits_available:
            # Calculate which bytes/bits to clear
            full_bytes = data_blocks // 8
            remaining_bits = data_blocks % 8

            # The byte containing the boundary
            if remaining_bits > 0:
                # Keep lower 'remaining_bits' bits, clear upper bits
                mask = (1 << remaining_bits) - 1
                bmblock[bitmap_offset + full_bytes] &= mask

            # Clear bytes past the boundary completely
            for i in range(bitmap_offset + full_bytes + 1, reserved_blksize):
                bmblock[i] = 0x00

        f.write(bmblock)

        # --- Root Directory Block (first data block) ---
        # This is a DBLK (directory block) but uses the regular block size (512)
        f.seek(data_start * blocksize)
        dirblock = bytearray(blocksize)

        # ID
        dirblock[0:2] = be16(DBLK_ID >> 16)
        dirblock[2:4] = be16(DBLK_ID & 0xffff)

        # datestamp
        dirblock[4:8] = be32(1)

        # anodenr (directory owner anode)
        dirblock[8:12] = be32(ANODE_ROOTDIR)

        # parent anodenr (0 for root)
        dirblock[12:16] = be32(0)

        # hashvalue placeholder
        dirblock[16:20] = be32(0)

        # No entries in empty root directory
        # Entries would start at offset 20

        f.write(dirblock)

    print("PFS3 filesystem created successfully!")


if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(f"Usage: {sys.argv[0]} <image-file> [blocksize]")
        sys.exit(1)

    filename = sys.argv[1]
    blocksize = int(sys.argv[2]) if len(sys.argv) > 2 else 512

    if not os.path.exists(filename):
        print(f"Error: {filename} does not exist")
        sys.exit(1)

    format_pfs3(filename, blocksize)
