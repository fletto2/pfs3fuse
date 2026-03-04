/*
 * PFS3 FUSE Filesystem Driver
 *
 * Read/write FUSE implementation for PFS3 (Amiga Professional File System 3).
 *
 * Usage: pfs3fuse <device/image> <mountpoint> [options]
 *
 * Options:
 *   -o offset=N      Partition offset in bytes (default: 0)
 *   -o ro            Read-only mode
 *   -d               Enable debug output
 */

#define FUSE_USE_VERSION 31

#include <fuse3/fuse.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include <errno.h>
#include <unistd.h>
#include <sys/types.h>
#include <pthread.h>

#include "pfs3.h"

/* Global volume context */
static struct pfs3_volume *g_vol = NULL;
static pthread_mutex_t g_vol_lock = PTHREAD_MUTEX_INITIALIZER;

/* Configuration options */
static struct pfs3_fuse_config {
    char *device;
    uint64_t offset;
    int partition;      /* -1 = not specified, 0+ = partition number */
    int list_partitions;
    int debug;
    int readonly;
} g_config;

/* Command-line options */
enum {
    KEY_LIST_PARTITIONS,
};

static struct fuse_opt pfs3_opts[] = {
    { "offset=%llu", offsetof(struct pfs3_fuse_config, offset), 0 },
    { "partition=%d", offsetof(struct pfs3_fuse_config, partition), 0 },
    { "debug", offsetof(struct pfs3_fuse_config, debug), 1 },
    { "ro", offsetof(struct pfs3_fuse_config, readonly), 1 },
    { "--list", -1U, KEY_LIST_PARTITIONS },
    { "-l", -1U, KEY_LIST_PARTITIONS },
    FUSE_OPT_END
};

/*
 * Path resolution - convert path to anode and file info
 */
static int resolve_path(const char *path, struct pfs3_fileinfo *info)
{
    if (!g_vol) {
        return -ENOENT;
    }

    /* Handle root directory */
    if (strcmp(path, "/") == 0) {
        memset(info, 0, sizeof(*info));
        info->anode = ANODE_ROOTDIR;
        info->type = ST_USERDIR;
        info->size = 0;
        strcpy(info->name, "/");
        return 0;
    }

    /* Parse path components */
    uint32_t current_anode = ANODE_ROOTDIR;
    char *pathcopy = strdup(path);
    if (!pathcopy) {
        return -ENOMEM;
    }

    char *saveptr;
    char *component = strtok_r(pathcopy + 1, "/", &saveptr);
    int result = 0;

    while (component && result == 0) {
        result = pfs3_lookup(g_vol, current_anode, component, info);
        if (result == 0) {
            current_anode = info->anode;
        }
        component = strtok_r(NULL, "/", &saveptr);
    }

    free(pathcopy);
    return result;
}

/*
 * Get parent directory anode
 */
static int get_parent_anode(const char *path, uint32_t *parent_anode, const char **basename)
{
    if (!g_vol) {
        return -ENOENT;
    }

    /* Find last slash */
    const char *last_slash = strrchr(path, '/');
    if (!last_slash || last_slash == path) {
        *parent_anode = ANODE_ROOTDIR;
        *basename = path + 1;
        return 0;
    }

    /* Get parent path */
    size_t parent_len = last_slash - path;
    char *parent_path = malloc(parent_len + 1);
    if (!parent_path) {
        return -ENOMEM;
    }
    memcpy(parent_path, path, parent_len);
    parent_path[parent_len] = '\0';

    struct pfs3_fileinfo parent_info;
    int result = resolve_path(parent_path, &parent_info);
    free(parent_path);

    if (result != 0) {
        return result;
    }

    if (parent_info.type != ST_USERDIR && parent_info.type != ST_ROOT) {
        return -ENOTDIR;
    }

    *parent_anode = parent_info.anode;
    *basename = last_slash + 1;
    return 0;
}

/*
 * Convert PFS3 protection bits to Unix mode
 */
static mode_t pfs3_prot_to_mode(uint32_t prot, int8_t type)
{
    mode_t mode = 0;
    uint32_t p = ~prot & 0x0F;

    if (p & 0x08) mode |= S_IRUSR;
    if (p & 0x04) mode |= S_IWUSR;
    if (p & 0x02) mode |= S_IXUSR;

    if (p & 0x08) mode |= S_IRGRP;
    if (p & 0x04) mode |= S_IWGRP;
    if (p & 0x02) mode |= S_IXGRP;

    if (p & 0x08) mode |= S_IROTH;
    if (p & 0x04) mode |= S_IWOTH;
    if (p & 0x02) mode |= S_IXOTH;

    if (type == ST_USERDIR || type == ST_LINKDIR || type == ST_ROOT) {
        mode |= S_IFDIR;
        if (mode & S_IRUSR) mode |= S_IXUSR;
        if (mode & S_IRGRP) mode |= S_IXGRP;
        if (mode & S_IROTH) mode |= S_IXOTH;
    } else if (type == ST_SOFTLINK) {
        mode |= S_IFLNK;
    } else {
        mode |= S_IFREG;
    }

    return mode;
}

/*
 * Convert Unix mode to PFS3 protection bits
 */
static uint32_t mode_to_pfs3_prot(mode_t mode)
{
    uint32_t prot = 0x0F;  /* All bits set = no permissions (inverted) */

    if (mode & S_IRUSR) prot &= ~0x08;
    if (mode & S_IWUSR) prot &= ~0x04;
    if (mode & S_IXUSR) prot &= ~0x02;

    return prot;
}

/*
 * FUSE getattr - get file attributes
 */
static int pfs3_fuse_getattr(const char *path, struct stat *stbuf,
                             struct fuse_file_info *fi)
{
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    memset(stbuf, 0, sizeof(struct stat));

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res == 0) {
        stbuf->st_mode = pfs3_prot_to_mode(info.protection, info.type);
        stbuf->st_nlink = 1;
        stbuf->st_uid = info.uid ? info.uid : getuid();
        stbuf->st_gid = info.gid ? info.gid : getgid();
        stbuf->st_size = info.size;
        stbuf->st_atime = info.mtime;
        stbuf->st_mtime = info.mtime;
        stbuf->st_ctime = info.mtime;

        if (info.type == ST_USERDIR || info.type == ST_LINKDIR || info.type == ST_ROOT) {
            stbuf->st_nlink = 2;
        }

        stbuf->st_blksize = g_vol->block_size;
        stbuf->st_blocks = (info.size + 511) / 512;
    }

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * Readdir callback data
 */
struct readdir_data {
    void *buf;
    fuse_fill_dir_t filler;
};

static int readdir_callback(const struct pfs3_fileinfo *info, void *data)
{
    struct readdir_data *rd = data;
    struct stat st;

    memset(&st, 0, sizeof(st));
    st.st_mode = pfs3_prot_to_mode(info->protection, info->type);
    st.st_size = info->size;

    return rd->filler(rd->buf, info->name, &st, 0, 0);
}

/*
 * FUSE readdir - read directory contents
 */
static int pfs3_fuse_readdir(const char *path, void *buf, fuse_fill_dir_t filler,
                             off_t offset, struct fuse_file_info *fi,
                             enum fuse_readdir_flags flags)
{
    (void)offset;
    (void)fi;
    (void)flags;

    pthread_mutex_lock(&g_vol_lock);

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    if (info.type != ST_USERDIR && info.type != ST_LINKDIR && info.type != ST_ROOT) {
        pthread_mutex_unlock(&g_vol_lock);
        return -ENOTDIR;
    }

    filler(buf, ".", NULL, 0, 0);
    filler(buf, "..", NULL, 0, 0);

    struct readdir_data rd = { .buf = buf, .filler = filler };
    res = pfs3_readdir(g_vol, info.anode, readdir_callback, &rd);

    pthread_mutex_unlock(&g_vol_lock);
    return res < 0 ? res : 0;
}

/*
 * FUSE open - open a file
 */
static int pfs3_fuse_open(const char *path, struct fuse_file_info *fi)
{
    pthread_mutex_lock(&g_vol_lock);

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    if (info.type == ST_USERDIR || info.type == ST_LINKDIR || info.type == ST_ROOT) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EISDIR;
    }

    /* Check write permissions */
    if ((fi->flags & O_ACCMODE) != O_RDONLY && g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    fi->keep_cache = 1;

    pthread_mutex_unlock(&g_vol_lock);
    return 0;
}

/*
 * FUSE read - read from a file
 */
static int pfs3_fuse_read(const char *path, char *buf, size_t size, off_t offset,
                          struct fuse_file_info *fi)
{
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    ssize_t bytes = pfs3_read_file(g_vol, info.anode, info.size, buf, size, offset);

    pthread_mutex_unlock(&g_vol_lock);
    return bytes < 0 ? (int)bytes : (int)bytes;
}

/*
 * FUSE write - write to a file
 */
static int pfs3_fuse_write(const char *path, const char *buf, size_t size,
                           off_t offset, struct fuse_file_info *fi)
{
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    uint64_t new_size = info.size;
    ssize_t bytes = pfs3_write_file(g_vol, info.anode, &new_size, buf, size, offset);

    if (bytes > 0 && new_size != info.size) {
        /* Update directory entry with new size */
        info.size = new_size;
        info.mtime = time(NULL);
        pfs3_update_entry(g_vol, &info);
    }

    pthread_mutex_unlock(&g_vol_lock);
    return bytes < 0 ? (int)bytes : (int)bytes;
}

/*
 * FUSE create - create a new file
 */
static int pfs3_fuse_create(const char *path, mode_t mode, struct fuse_file_info *fi)
{
    (void)mode;
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    uint32_t parent_anode;
    const char *basename;
    int res = get_parent_anode(path, &parent_anode, &basename);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    uint32_t new_anode;
    res = pfs3_create_entry(g_vol, parent_anode, basename, ST_FILE, &new_anode);

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE mkdir - create a directory
 */
static int pfs3_fuse_mkdir(const char *path, mode_t mode)
{
    (void)mode;

    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    uint32_t parent_anode;
    const char *basename;
    int res = get_parent_anode(path, &parent_anode, &basename);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    uint32_t new_anode;
    res = pfs3_create_entry(g_vol, parent_anode, basename, ST_USERDIR, &new_anode);

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE unlink - remove a file
 */
static int pfs3_fuse_unlink(const char *path)
{
    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    uint32_t parent_anode;
    const char *basename;
    int res = get_parent_anode(path, &parent_anode, &basename);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    res = pfs3_remove_entry(g_vol, parent_anode, basename);

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE rmdir - remove a directory
 */
static int pfs3_fuse_rmdir(const char *path)
{
    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    uint32_t parent_anode;
    const char *basename;
    int res = get_parent_anode(path, &parent_anode, &basename);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    res = pfs3_remove_entry(g_vol, parent_anode, basename);

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE truncate - truncate a file
 */
static int pfs3_fuse_truncate(const char *path, off_t size,
                              struct fuse_file_info *fi)
{
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    if (info.type == ST_USERDIR || info.type == ST_ROOT) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EISDIR;
    }

    uint64_t new_size = info.size;
    res = pfs3_truncate_file(g_vol, info.anode, &new_size, size);

    if (res == 0) {
        info.size = new_size;
        info.mtime = time(NULL);
        pfs3_update_entry(g_vol, &info);
    }

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE utimens - update timestamps
 */
static int pfs3_fuse_utimens(const char *path, const struct timespec tv[2],
                             struct fuse_file_info *fi)
{
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    /* Use mtime (tv[1]) */
    info.mtime = tv[1].tv_sec;
    res = pfs3_update_entry(g_vol, &info);

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE chmod - change permissions
 */
static int pfs3_fuse_chmod(const char *path, mode_t mode,
                           struct fuse_file_info *fi)
{
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    info.protection = mode_to_pfs3_prot(mode);
    res = pfs3_update_entry(g_vol, &info);

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE chown - change owner
 */
static int pfs3_fuse_chown(const char *path, uid_t uid, gid_t gid,
                           struct fuse_file_info *fi)
{
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    if (uid != (uid_t)-1) info.uid = uid;
    if (gid != (gid_t)-1) info.gid = gid;
    res = pfs3_update_entry(g_vol, &info);

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE readlink - read symbolic link target
 */
static int pfs3_fuse_readlink(const char *path, char *buf, size_t size)
{
    pthread_mutex_lock(&g_vol_lock);

    struct pfs3_fileinfo info;
    int res = resolve_path(path, &info);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    if (info.type != ST_SOFTLINK) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EINVAL;
    }

    ssize_t bytes = pfs3_read_file(g_vol, info.anode, info.size, buf, size - 1, 0);
    if (bytes < 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return (int)bytes;
    }

    buf[bytes] = '\0';

    pthread_mutex_unlock(&g_vol_lock);
    return 0;
}

/*
 * FUSE symlink - create symbolic link
 */
static int pfs3_fuse_symlink(const char *target, const char *path)
{
    pthread_mutex_lock(&g_vol_lock);

    if (g_vol->readonly) {
        pthread_mutex_unlock(&g_vol_lock);
        return -EROFS;
    }

    uint32_t parent_anode;
    const char *basename;
    int res = get_parent_anode(path, &parent_anode, &basename);

    if (res != 0) {
        pthread_mutex_unlock(&g_vol_lock);
        return res;
    }

    uint32_t new_anode;
    res = pfs3_create_entry(g_vol, parent_anode, basename, ST_SOFTLINK, &new_anode);

    if (res == 0) {
        /* Write link target to file */
        struct pfs3_fileinfo info;
        if (pfs3_lookup(g_vol, parent_anode, basename, &info) == 0) {
            uint64_t size = 0;
            pfs3_write_file(g_vol, info.anode, &size, target, strlen(target), 0);
            info.size = size;
            pfs3_update_entry(g_vol, &info);
        }
    }

    pthread_mutex_unlock(&g_vol_lock);
    return res;
}

/*
 * FUSE fsync - sync file to disk
 */
static int pfs3_fuse_fsync(const char *path, int datasync,
                           struct fuse_file_info *fi)
{
    (void)path;
    (void)datasync;
    (void)fi;

    pthread_mutex_lock(&g_vol_lock);
    int res = pfs3_sync(g_vol);
    pthread_mutex_unlock(&g_vol_lock);

    return res;
}

/*
 * FUSE statfs - get filesystem statistics
 */
static int pfs3_fuse_statfs(const char *path, struct statvfs *stbuf)
{
    (void)path;

    pthread_mutex_lock(&g_vol_lock);

    if (!g_vol) {
        pthread_mutex_unlock(&g_vol_lock);
        return -ENOENT;
    }

    memset(stbuf, 0, sizeof(struct statvfs));

    stbuf->f_bsize = g_vol->block_size;
    stbuf->f_frsize = g_vol->block_size;
    stbuf->f_blocks = g_vol->num_blocks;
    stbuf->f_bfree = g_vol->alloc.blocks_free;
    stbuf->f_bavail = stbuf->f_bfree;
    stbuf->f_files = 0;
    stbuf->f_ffree = 0;
    stbuf->f_namemax = g_vol->longfn ? FNSIZE : 31;

    if (g_vol->readonly) {
        stbuf->f_flag = ST_RDONLY;
    }

    pthread_mutex_unlock(&g_vol_lock);
    return 0;
}

/*
 * FUSE init - initialize filesystem
 */
static void *pfs3_fuse_init(struct fuse_conn_info *conn, struct fuse_config *cfg)
{
    (void)conn;

    cfg->kernel_cache = 1;
    cfg->auto_cache = 1;
    cfg->entry_timeout = 60;
    cfg->attr_timeout = 60;
    cfg->negative_timeout = 30;

    return NULL;
}

/*
 * FUSE destroy - cleanup
 */
static void pfs3_fuse_destroy(void *private_data)
{
    (void)private_data;

    pthread_mutex_lock(&g_vol_lock);
    if (g_vol) {
        pfs3_unmount(g_vol);
        g_vol = NULL;
    }
    pthread_mutex_unlock(&g_vol_lock);
}

/*
 * FUSE operations
 */
static const struct fuse_operations pfs3_fuse_ops = {
    .init       = pfs3_fuse_init,
    .destroy    = pfs3_fuse_destroy,
    .getattr    = pfs3_fuse_getattr,
    .readdir    = pfs3_fuse_readdir,
    .open       = pfs3_fuse_open,
    .read       = pfs3_fuse_read,
    .write      = pfs3_fuse_write,
    .create     = pfs3_fuse_create,
    .mkdir      = pfs3_fuse_mkdir,
    .unlink     = pfs3_fuse_unlink,
    .rmdir      = pfs3_fuse_rmdir,
    .truncate   = pfs3_fuse_truncate,
    .utimens    = pfs3_fuse_utimens,
    .chmod      = pfs3_fuse_chmod,
    .chown      = pfs3_fuse_chown,
    .readlink   = pfs3_fuse_readlink,
    .symlink    = pfs3_fuse_symlink,
    .fsync      = pfs3_fuse_fsync,
    .statfs     = pfs3_fuse_statfs,
};

/*
 * Process command-line options
 */
static int pfs3_opt_proc(void *data, const char *arg, int key,
                         struct fuse_args *outargs)
{
    (void)data;
    (void)outargs;

    switch (key) {
        case FUSE_OPT_KEY_NONOPT:
            if (!g_config.device) {
                g_config.device = strdup(arg);
                return 0;
            }
            return 1;

        case KEY_LIST_PARTITIONS:
            g_config.list_partitions = 1;
            return 0;

        default:
            return 1;
    }
}

static void usage(const char *progname)
{
    fprintf(stderr,
            "Usage: %s <device/image> <mountpoint> [options]\n"
            "       %s <device/image> --list\n"
            "\n"
            "PFS3 filesystem options:\n"
            "    -o partition=N     Mount partition N (0-indexed, auto-detects offset)\n"
            "    -o offset=N        Partition offset in bytes (default: 0)\n"
            "    -o ro              Read-only mount\n"
            "    -o debug           Enable debug output\n"
            "    --list, -l         List partitions in disk image and exit\n"
            "\n"
            "General FUSE options:\n"
            "    -f                 Foreground operation\n"
            "    -d                 FUSE debug mode\n"
            "\n", progname, progname);
}

/*
 * Convert dostype to string
 */
static const char *dostype_to_string(uint32_t dostype)
{
    static char buf[16];
    switch (dostype) {
        case 0x50465301: return "PFS\\1";
        case 0x50465302: return "PFS\\2";
        case 0x50465303: return "PFS\\3";
        case 0x6D754146: return "muAF";
        case 0x6D755046: return "muPF";
        case 0x444F5300: return "DOS\\0";
        case 0x444F5301: return "DOS\\1";
        case 0x444F5302: return "DOS\\2";
        case 0x444F5303: return "DOS\\3";
        case 0x444F5304: return "DOS\\4";
        case 0x444F5305: return "DOS\\5";
        case 0x444F5306: return "DOS\\6";
        case 0x444F5307: return "DOS\\7";
        case 0x53465300: return "SFS\\0";
        default:
            snprintf(buf, sizeof(buf), "%08X", dostype);
            return buf;
    }
}

/*
 * List partitions in disk image
 */
static int list_partitions(const char *device)
{
    struct pfs3_partition_info *partitions = NULL;
    int count = 0;

    if (pfs3_scan_partitions(device, &partitions, &count) != 0) {
        fprintf(stderr, "Error: No RDB partition table found in %s\n", device);
        return 1;
    }

    if (count == 0) {
        printf("No partitions found in %s\n", device);
        return 0;
    }

    printf("Partitions in %s:\n\n", device);
    printf("  #  Name     Type     Offset           Size             PFS3\n");
    printf("---- -------- -------- ---------------- ---------------- ----\n");

    for (int i = 0; i < count; i++) {
        struct pfs3_partition_info *p = &partitions[i];
        printf("  %d  %-8s %-8s %16llu %16llu %s\n",
               i,
               p->name,
               dostype_to_string(p->dostype),
               (unsigned long long)p->offset,
               (unsigned long long)p->size,
               p->is_pfs3 ? "Yes" : "No");
    }

    printf("\nTo mount partition N: %s <image> <mountpoint> -o partition=N\n",
           g_config.device ? "pfs3fuse" : "pfs3fuse");

    pfs3_free_partitions(partitions);
    return 0;
}

int main(int argc, char *argv[])
{
    struct fuse_args args = FUSE_ARGS_INIT(argc, argv);

    memset(&g_config, 0, sizeof(g_config));
    g_config.partition = -1;  /* Not specified */

    if (fuse_opt_parse(&args, &g_config, pfs3_opts, pfs3_opt_proc) == -1) {
        return 1;
    }

    if (!g_config.device) {
        usage(argv[0]);
        return 1;
    }

    /* Handle --list option */
    if (g_config.list_partitions) {
        int ret = list_partitions(g_config.device);
        free(g_config.device);
        fuse_opt_free_args(&args);
        return ret;
    }

    /* If partition is specified, get offset from RDB */
    if (g_config.partition >= 0) {
        struct pfs3_partition_info *partitions = NULL;
        int count = 0;

        if (pfs3_scan_partitions(g_config.device, &partitions, &count) != 0) {
            fprintf(stderr, "Error: No RDB partition table found in %s\n", g_config.device);
            free(g_config.device);
            fuse_opt_free_args(&args);
            return 1;
        }

        if (g_config.partition >= count) {
            fprintf(stderr, "Error: Partition %d not found (have %d partitions)\n",
                    g_config.partition, count);
            pfs3_free_partitions(partitions);
            free(g_config.device);
            fuse_opt_free_args(&args);
            return 1;
        }

        struct pfs3_partition_info *p = &partitions[g_config.partition];
        if (!p->is_pfs3) {
            fprintf(stderr, "Warning: Partition %d (%s) is not PFS3 (type: %s)\n",
                    g_config.partition, p->name, dostype_to_string(p->dostype));
        }

        g_config.offset = p->offset;
        printf("Partition %d (%s): offset=%llu, size=%llu\n",
               g_config.partition, p->name,
               (unsigned long long)p->offset,
               (unsigned long long)p->size);

        pfs3_free_partitions(partitions);
    }

    /* Mount the PFS3 volume */
    g_vol = pfs3_mount(g_config.device, g_config.offset, g_config.readonly);
    if (!g_vol) {
        fprintf(stderr, "Error: Failed to mount PFS3 volume from %s\n", g_config.device);
        free(g_config.device);
        fuse_opt_free_args(&args);
        return 1;
    }

    printf("Mounted PFS3 volume '%s' from %s (%s)\n",
           g_vol->name, g_config.device,
           g_vol->readonly ? "read-only" : "read-write");

    /* Add ro option if readonly */
    if (g_config.readonly) {
        fuse_opt_add_arg(&args, "-o");
        fuse_opt_add_arg(&args, "ro");
    }

    int ret = fuse_main(args.argc, args.argv, &pfs3_fuse_ops, NULL);

    fuse_opt_free_args(&args);
    free(g_config.device);

    return ret;
}
