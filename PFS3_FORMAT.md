# PFS3 (Professional File System 3) On-Disk Format Specification

This document provides a comprehensive specification of the PFS3 filesystem on-disk format based on analysis of the original Amiga source code.

## Table of Contents
1. [Overview](#overview)
2. [Disk Layout](#disk-layout)
3. [Block Types](#block-types)
4. [Data Structures](#data-structures)
5. [Allocation System](#allocation-system)
6. [Directory System](#directory-system)
7. [Anode System](#anode-system)
8. [Special Features](#special-features)
9. [Byte Ordering](#byte-ordering)

---

## Overview

PFS3 is a high-performance filesystem originally developed for the Commodore Amiga. Key characteristics:

- **Block-based**: Uses fixed-size blocks (512, 1024, 2048, or 4096 bytes)
- **Reserved block area**: Metadata stored in a separate "reserved" area
- **Anode-based allocation**: Files and directories use "anodes" to track block chains
- **Atomic updates**: Changes are committed atomically via datestamp mechanism
- **Maximum disk size**: Up to ~1.6TB with 4K reserved blocks

### Disk Type Identifiers

| ID | Value | Description |
|----|-------|-------------|
| `ID_PFS_DISK` | `0x50465301` ('PFS\1') | Standard PFS3 disk |
| `ID_PFS2_DISK` | `0x50465302` ('PFS\2') | Extended format (resblksize > 1024 or logical block > 512) |
| `ID_BUSY` | `0x42555359` ('BUSY') | Disk is being formatted/modified |
| `ID_MUAF_DISK` | `0x6D754146` ('muAF') | Multiuser AFS disk |
| `ID_MUPFS_DISK` | `0x6D755046` ('muPF') | Multiuser PFS disk |
| `ID_AFS_DISK` | `0x41465301` ('AFS\1') | AFS format disk |

---

## Disk Layout

The disk is divided into several regions:

```
+------------------+  Block 0
|   Boot Block 0   |
+------------------+  Block 1
|   Boot Block 1   |
+------------------+  Block 2
|    Root Block    |
| + Reserved Bitmap|
+------------------+  Block 2 + rblkcluster
|  Reserved Area   |
|  (metadata)      |
|   - Anodes       |
|   - Directories  |
|   - Bitmaps      |
|   - Indexes      |
+------------------+  lastreserved + 1
|   Data Blocks    |
|   (file data)    |
|                  |
+------------------+  End of disk
```

### Block Addressing

- **Boot blocks**: Blocks 0-1 (always 512 bytes each regardless of logical block size)
- **Root block**: Block 2 (size = `reserved_blksize`)
- **Reserved area**: From `firstreserved` to `lastreserved`
- **Data area**: From `lastreserved + 1` to end of disk

---

## Block Types

### Block ID Constants

| ID | Hex Value | Description |
|----|-----------|-------------|
| `DBLKID` | `0x4442` ('DB') | Directory block |
| `ABLKID` | `0x4142` ('AB') | Anode block |
| `IBLKID` | `0x4942` ('IB') | Index block |
| `BMBLKID` | `0x424D` ('BM') | Bitmap block |
| `BMIBLKID` | `0x4D49` ('MI') | Bitmap index block |
| `DELDIRID` | `0x4444` ('DD') | Delete directory block |
| `EXTENSIONID` | `0x4558` ('EX') | Root block extension |
| `SBLKID` | `0x5342` ('SB') | Super block (index of index blocks) |

---

## Data Structures

### Boot Block (512 bytes)

```c
struct bootblock {
    LONG  disktype;         // 'PFS\1' or 'PFS\2'
    UBYTE reserved[508];    // Boot code (optional)
};
```

### Root Block

The root block is the central metadata structure. Size = `reserved_blksize` (1024-4096 bytes).

```c
struct rootblock {
    LONG   disktype;            // Offset 0: 'PFS\1' or 'PFS\2'
    ULONG  options;             // Offset 4: Feature flags (see below)
    ULONG  datestamp;           // Offset 8: Transaction counter
    UWORD  creationday;         // Offset 12: Days since Jan 1, 1978
    UWORD  creationminute;      // Offset 14: Minutes past midnight
    UWORD  creationtick;        // Offset 16: Ticks past minute (50/sec)
    UWORD  protection;          // Offset 18: Volume protection bits
    UBYTE  diskname[32];        // Offset 20: Pascal string (len + chars)
    ULONG  lastreserved;        // Offset 52: Last reserved block number
    ULONG  firstreserved;       // Offset 56: First reserved block number
    ULONG  reserved_free;       // Offset 60: Free reserved blocks count
    UWORD  reserved_blksize;    // Offset 64: Reserved block size (1024/2048/4096)
    UWORD  rblkcluster;         // Offset 66: Sectors in rootblock + bitmap
    ULONG  blocksfree;          // Offset 68: Free data blocks count
    ULONG  alwaysfree;          // Offset 72: Minimum free blocks to keep
    ULONG  roving_ptr;          // Offset 76: Roving allocation pointer
    ULONG  deldir;              // Offset 80: Delete directory (old format)
    ULONG  disksize;            // Offset 84: Disk size in sectors
    ULONG  extension;           // Offset 88: Root block extension block#
    ULONG  not_used;            // Offset 92

    // Offset 96: Index arrays (layout depends on disk size)
    union {
        struct {  // Small disk mode
            ULONG bitmapindex[5];      // 5 bitmap index blocks
            ULONG indexblocks[99];     // 99 anode index blocks
        } small;
        struct {  // Large disk mode (supermode)
            ULONG bitmapindex[104];    // 104 bitmap index blocks
        } large;
    } idx;

    // Reserved bitmap follows immediately after rootblock structure
    // Size = ceil(numreserved / 32) * 4 bytes
};
```

### Root Block Options Flags

| Flag | Value | Description |
|------|-------|-------------|
| `MODE_HARDDISK` | 0x0001 | Hard disk mode (required) |
| `MODE_SPLITTED_ANODES` | 0x0002 | Anode number split mode |
| `MODE_DIR_EXTENSION` | 0x0004 | Directory extension support |
| `MODE_DELDIR` | 0x0008 | Delete directory enabled |
| `MODE_SIZEFIELD` | 0x0010 | Disk size in rootblock |
| `MODE_EXTENSION` | 0x0020 | Root block extension present |
| `MODE_DATESTAMP` | 0x0040 | Datestamp enabled at format |
| `MODE_SUPERINDEX` | 0x0080 | Super index mode (large disks) |
| `MODE_SUPERDELDIR` | 0x0100 | Extended delete directory |
| `MODE_EXTROVING` | 0x0200 | Extended roving pointer |
| `MODE_LONGFN` | 0x0400 | Long filename support |
| `MODE_LARGEFILE` | 0x0800 | >4GB file size support |
| `MODE_STORED_GEOM` | 0x1000 | Geometry stored at format |

### Root Block Extension

```c
struct rootblockextension {
    UWORD  id;                  // 'EX' (0x4558)
    UWORD  not_used_1;
    ULONG  ext_options;
    ULONG  datestamp;
    ULONG  pfs2version;         // PFS2 version at format time
    UWORD  root_date[3];        // Root dir datestamp [days, mins, ticks]
    UWORD  volume_date[3];      // Volume datestamp
    struct postponed_op tobedone;  // Postponed operation info
    ULONG  reserved_roving;     // Reserved block roving pointer
    UWORD  rovingbit;           // Bit number in roving bitmap field
    UWORD  curranseqnr;         // Anode allocation roving pointer
    UWORD  deldirroving;        // Delete dir roving pointer
    UWORD  deldirsize;          // Size of delete directory
    UWORD  fnsize;              // Filename size (18+ characters)
    UWORD  not_used_2[3];
    ULONG  superindex[16];      // Super index blocks (large disks)
    UWORD  dd_uid;              // Delete dir user id
    UWORD  dd_gid;              // Delete dir group id
    ULONG  dd_protection;       // Delete dir protection
    UWORD  dd_creationday;
    UWORD  dd_creationminute;
    UWORD  dd_creationtick;
    UWORD  not_used_3;
    ULONG  deldir[32];          // 32 delete dir blocks
    ULONG  dosenvec[17];        // DosEnvec at format time
};

struct postponed_op {
    ULONG  operation_id;        // Operation type (0 = none)
    ULONG  argument1;
    ULONG  argument2;
    ULONG  argument3;
};
```

### Bitmap Block

Used for tracking free/used data blocks.

```c
struct bitmapblock {
    UWORD  id;              // 'BM' (0x424D)
    UWORD  not_used;
    ULONG  datestamp;       // Transaction counter
    ULONG  seqnr;           // Sequence number
    ULONG  bitmap[0];       // Bitmap data (1 = free, 0 = used)
};
```

Bitmap calculations:
- Bits per block: `(reserved_blksize - 12) * 8`
- Longs per block: `(reserved_blksize / 4) - 3`
- Blocks tracked per bitmap block: `(reserved_blksize - 12) * 8`

### Bitmap Index Block

```c
struct indexblock {
    UWORD  id;              // 'MI' (0x4D49)
    UWORD  not_used;
    ULONG  datestamp;
    ULONG  seqnr;
    LONG   index[0];        // Block numbers of bitmap blocks
};
```

### Anode Block

Anodes track block chains for files and directories.

```c
struct anodeblock {
    UWORD  id;              // 'AB' (0x4142)
    UWORD  not_used;
    ULONG  datestamp;
    ULONG  seqnr;
    ULONG  not_used_2;
    struct anode nodes[0];  // Array of anodes
};

struct anode {
    ULONG  clustersize;     // Number of contiguous blocks
    ULONG  blocknr;         // Starting block number
    ULONG  next;            // Next anode number (0 = end)
};
```

Anode calculations:
- Anodes per block: `(reserved_blksize - 16) / 12`
- For 1K blocks: 84 anodes
- For 2K blocks: 169 anodes
- For 4K blocks: 340 anodes

### Anode Number Encoding (Split Mode)

In `MODE_SPLITTED_ANODES`, the 32-bit anode number is split:

```c
typedef struct {
    UWORD seqnr;    // Anode block sequence number (high 16 bits)
    UWORD offset;   // Offset within block (low 16 bits)
} anodenr_t;
```

### Predefined Anode Numbers

| Anode | Value | Description |
|-------|-------|-------------|
| `ANODE_EOF` | 0 | End of chain marker |
| `ANODE_BADBLOCKS` | 4 | Bad blocks list (reserved) |
| `ANODE_ROOTDIR` | 5 | Root directory anode |
| `ANODE_USERFIRST` | 6 | First user-allocatable anode |

### Index Block

Used to index anode blocks.

```c
struct indexblock {
    UWORD  id;              // 'IB' (0x4942)
    UWORD  not_used;
    ULONG  datestamp;
    ULONG  seqnr;
    LONG   index[0];        // Block numbers of anode blocks
};
```

Index entries per block: `(reserved_blksize - 12) / 4`

### Super Block

For large disks, indexes the index blocks.

```c
struct superblock {
    UWORD  id;              // 'SB' (0x5342)
    UWORD  not_used;
    ULONG  datestamp;
    ULONG  seqnr;
    LONG   index[0];        // Block numbers of index blocks
};
```

### Directory Block

```c
struct dirblock {
    UWORD  id;              // 'DB' (0x4442)
    UWORD  not_used;
    ULONG  datestamp;
    UWORD  not_used_2[2];
    ULONG  anodenr;         // Anode of this directory
    ULONG  parent;          // Parent directory anode
    UBYTE  entries[0];      // Directory entries
};
```

### Directory Entry

Variable-length structure within directory blocks.

```c
struct direntry {
    UBYTE  next;            // Offset to next entry (0 = last)
    BYTE   type;            // Entry type (see below)
    ULONG  anode;           // Anode number
    ULONG  fsize;           // File size (low 32 bits)
    UWORD  creationday;     // Days since Jan 1, 1978
    UWORD  creationminute;
    UWORD  creationtick;
    UBYTE  protection;      // Protection bits
    UBYTE  nlength;         // Filename length
    UBYTE  startofname;     // First char of filename
    // Followed by: rest of filename, comment length, comment
};
```

**Entry Type Values**:

| Type | Value | Description |
|------|-------|-------------|
| `ST_FILE` | -3 | Regular file |
| `ST_LINKFILE` | -4 | Hard link to file |
| `ST_ROOT` | 1 | Root directory |
| `ST_USERDIR` | 2 | Directory |
| `ST_SOFTLINK` | 3 | Soft link |
| `ST_LINKDIR` | 4 | Hard link to directory |
| `ST_ROLLOVERFILE` | -16 | Rollover file |

### Extra Fields (Extension)

When `MODE_DIR_EXTENSION` is enabled, additional fields follow the comment:

```c
struct extrafields {
    ULONG  link;            // Link anode number
    UWORD  uid;             // User ID (multiuser)
    UWORD  gid;             // Group ID (multiuser)
    ULONG  prot;            // Extended protection bits
    ULONG  virtualsize;     // Rollover virtual size
    ULONG  rollpointer;     // Rollover pointer
    UWORD  fsizex;          // File size bits 32-47 (>4GB)
};
```

### Delete Directory Block

For storing deleted files for potential recovery.

```c
struct deldirblock {
    UWORD  id;              // 'DD' (0x4444)
    UWORD  not_used;
    ULONG  datestamp;
    ULONG  seqnr;
    UWORD  not_used_2[2];
    UWORD  not_used_3;
    UWORD  uid;
    UWORD  gid;
    ULONG  protection;
    UWORD  creationday;
    UWORD  creationminute;
    UWORD  creationtick;
    struct deldirentry entries[0];  // Up to 31 entries
};

struct deldirentry {
    ULONG  anodenr;
    ULONG  fsize;
    UWORD  creationday;
    UWORD  creationminute;
    UWORD  creationtick;
    UBYTE  filename[16];    // Truncated filename
    UWORD  fsizex;          // Extended file size
};
```

---

## Allocation System

### Data Block Allocation

1. **Roving pointer**: Allocation starts from `rootblock->roving_ptr`
2. **Bitmap scanning**: Scan bitmap blocks for free bits (1 = free)
3. **Cluster extension**: Try to extend existing clusters before fragmenting
4. **Free space**: Track via `blocksfree` and `alwaysfree`

### Reserved Block Allocation

1. **Reserved bitmap**: Located immediately after rootblock
2. **Reserved roving**: Uses `reserved_roving` pointer
3. **Cluster size**: Reserved blocks allocated in `rescluster` units

### To-Be-Freed Cache

Blocks are not immediately freed but cached:
- `tobefreed[][]`: User block cache (256 entries)
- `reservedtobefreed[]`: Reserved block cache (512+ entries)
- Committed during `UpdateDisk()`

---

## Directory System

### Directory Structure

- Root directory has anode `ANODE_ROOTDIR` (5)
- Directories are chains of directory blocks
- Each block contains variable-length entries
- Entries sorted by hash of name

### Path Resolution

1. Start from root or lock
2. Parse path components separated by '/' or ':'
3. ':' after name = volume reference
4. '/' = directory separator or parent (..)
5. Resolve soft/hard links as needed

### Filename Handling

- Default max: 31 characters (Amiga DOS compatible)
- Extended: 107 characters with `MODE_LONGFN`
- Case-insensitive comparison
- International character support

---

## Anode System

### Hierarchy (Large Disks)

```
Root Block Extension
        |
   Super Blocks (16 max)
        |
   Index Blocks
        |
   Anode Blocks
        |
     Anodes
```

### Hierarchy (Small Disks)

```
Root Block
     |
Index Blocks (99 in rootblock)
     |
Anode Blocks
     |
  Anodes
```

### Anode Chain

Files/directories are represented as chains of anodes:

```
Anode 1          Anode 2          Anode 3
+-----------+    +-----------+    +-----------+
| cluster=5 |    | cluster=3 |    | cluster=10|
| block=100 |--->| block=200 |--->| block=300 |
| next=A2   |    | next=A3   |    | next=0    |
+-----------+    +-----------+    +-----------+
   |                 |                 |
   v                 v                 v
Blocks 100-104   Blocks 200-202   Blocks 300-309
```

---

## Special Features

### Delete Directory (Trash)

- Enabled with `MODE_DELDIR`
- Stores deleted files for recovery
- Up to 31 entries per deldirblock
- Up to 32 deldirblocks with `MODE_SUPERDELDIR`
- Access via `@` prefix: `volume:.deldir/@filename`

### Rollover Files

- Type `ST_ROLLOVERFILE` (-16)
- Circular buffer implementation
- Fixed file size, data wraps around
- Used for log files

### Large File Support

- `MODE_LARGEFILE` enables >4GB files
- `fsizex` stores bits 32-47 of file size
- Maximum file size: ~281TB theoretical

### Atomic Updates

1. All changes collected in memory
2. `UpdateDisk()` commits atomically:
   - Remove empty blocks
   - Update free lists
   - Write all modified blocks to new locations
   - Update rootblock (datestamp++)
3. Datestamp ensures consistency

### Soft Protection

- Write protection without hardware lock
- Key-based unlock mechanism
- Error-induced protection on I/O errors

---

## Byte Ordering

PFS3 uses **big-endian** byte ordering throughout (Motorola 68000 native):

- All multi-byte integers stored MSB first
- Block IDs (UWORD) are big-endian
- Anode numbers are big-endian
- Bitmap bits: bit 31 = lowest block number in longword

---

## Limits Summary

| Parameter | 1K Resblk | 2K Resblk | 4K Resblk |
|-----------|-----------|-----------|-----------|
| Bitmap entries/block | 253 | 509 | 1021 |
| Anodes/block | 84 | 169 | 340 |
| Indexes/block | 253 | 509 | 1021 |
| Max disk (small mode) | 5 GB | - | - |
| Max disk (super mode) | 104 GB | 411 GB | 1.6 TB |
| Max filename | 107 chars | 107 chars | 107 chars |
| Max file size | 4 GB or 281 TB | same | same |

---

## Reserved Block Calculations

```
Reserved area size = 2 * sqrt(numblocks) + fixed_overhead

Where:
- numblocks = total disk blocks
- fixed_overhead accounts for minimum structures

Reserved block count = (lastreserved - firstreserved + 1) / rescluster
```

---

## Implementation Notes

### Reading a PFS3 Volume

1. Read boot blocks (sectors 0-1)
2. Read rootblock (sector 2, size = 512 or as specified)
3. Parse reserved bitmap (follows rootblock)
4. If `MODE_EXTENSION`: read rootblock extension
5. Load index structure based on mode:
   - Small: indexes from rootblock
   - Super: superblocks from extension
6. Read anode 5 for root directory
7. Parse directory blocks following anode chain

### Writing to PFS3

1. Allocate data blocks from bitmap
2. Allocate/extend anodes for file chain
3. Create/update directory entry
4. Mark all changed blocks dirty
5. Call UpdateDisk() to commit:
   - Allocate new reserved blocks
   - Write all dirty blocks
   - Free old reserved blocks
   - Update rootblock
