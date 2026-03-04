# PFS3 FUSE Filesystem Driver

A FUSE filesystem driver for mounting PFS3 (Professional File System 3) disk images and partitions from the Commodore Amiga on Linux. Supports full read-write access.

## Features

- Full read-write access to PFS3 filesystems
- Support for standard PFS3 and extended PFS2 formats
- Support for 512, 1024, 2048, and 4096 byte blocks
- Long filename support (up to 107 characters)
- Hard and soft link support
- Large file support (>4GB files)
- Multiuser UID/GID support
- **Automatic RDB partition detection** - mount by partition number

## Requirements

- Linux kernel with FUSE support
- libfuse3 development libraries
- GCC compiler

### Installing Dependencies

**Debian/Ubuntu:**
```bash
sudo apt-get install libfuse3-dev pkg-config
```

**Fedora/RHEL:**
```bash
sudo dnf install fuse3-devel pkgconfig
```

**Arch Linux:**
```bash
sudo pacman -S fuse3
```

## Building

```bash
make
```

For debug build with extra output:
```bash
make debug
```

## Usage

### Basic Usage

```bash
# Mount a disk image
./pfs3fuse /path/to/disk.img /mnt/pfs3

# Mount a partition on a device
./pfs3fuse /dev/sdb1 /mnt/pfs3

# Unmount
fusermount -u /mnt/pfs3
```

### Options

```
pfs3fuse <device/image> <mountpoint> [options]
pfs3fuse <device/image> --list

PFS3 filesystem options:
    -o partition=N     Mount partition N (0-indexed, auto-detects offset)
    -o offset=N        Partition offset in bytes (default: 0)
    -o ro              Read-only mount
    -o debug           Enable debug output
    --list, -l         List partitions in disk image and exit

General FUSE options:
    -f                 Foreground operation
    -d                 FUSE debug mode
```

### Mounting from an ADF or HDF file

For simple disk images that are just raw PFS3 filesystems:

```bash
./pfs3fuse disk.hdf /mnt/pfs3
```

### Mounting from a Hard Disk Image with RDB

If your disk image has a Rigid Disk Block (RDB) partition table (common with Amiga hard disk images), use the built-in partition detection:

```bash
# List all partitions
./pfs3fuse harddisk.hdf --list

# Example output:
#   #  Name     Type     Offset           Size             PFS3
# ---- -------- -------- ---------------- ---------------- ----
#   0  DH0      DOS\3              131072        419430400 No
#   1  DH1      PFS\3          419561472       2040004608 Yes
#   2  DH2      PFS\3         2459566080       2040004608 Yes

# Mount partition 1 (DH1)
./pfs3fuse harddisk.hdf /mnt/pfs3 -o partition=1
```

Alternatively, you can specify the offset manually:

```bash
./pfs3fuse harddisk.hdf /mnt/pfs3 -o offset=419561472
```

## Limitations

- **No delete directory access**: The `.deldir` (trash) is not accessible
- **No rollover file support**: Rollover files appear as regular files
- **Single partition**: Only one partition can be mounted at a time

## Filesystem Recognition

The driver recognizes the following PFS3 disk type identifiers:

| ID | Description |
|----|-------------|
| PFS\1 | Standard PFS3 format |
| PFS\2 | Extended PFS3 format (large blocks/disks) |
| muAF | Multiuser AFS format |
| muPF | Multiuser PFS format |

## Technical Details

PFS3 uses big-endian byte ordering (Motorola 68000 native). The driver handles all byte-swapping automatically.

Key filesystem structures:
- **Root Block**: Located at sector 2, contains volume metadata
- **Reserved Area**: Contains metadata blocks (anodes, directories, bitmaps)
- **Data Area**: Contains actual file data
- **Anode Chain**: Tracks block allocation for files/directories

For detailed format documentation, see [PFS3_FORMAT.md](PFS3_FORMAT.md).

## Troubleshooting

### "Not a PFS3 disk"
- Verify the disk image contains a valid PFS3 filesystem
- Check if you need to specify a partition offset
- Ensure the file is not corrupted

### "Permission denied"
- Run with sudo if accessing block devices
- Check file/directory permissions on the image file

### "Transport endpoint is not connected"
- The mount point became stale; unmount and remount:
  ```bash
  fusermount -u /mnt/pfs3
  ./pfs3fuse disk.hdf /mnt/pfs3
  ```

## License

This implementation is based on analysis of the original PFS3 source code.
