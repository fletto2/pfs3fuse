/*
 * Write test file to PFS3 partition
 */
#include <stdio.h>
#include <string.h>
#include "pfs3.h"

int main(int argc, char *argv[])
{
    const char *image = "/tmp/pfs3test.hdf";
    uint64_t offset = 0;  /* Standard PFS3 partition */

    printf("Mounting PFS3 partition at offset 0x%lx...\n", offset);

    struct pfs3_volume *vol = pfs3_mount(image, offset, false);
    if (!vol) {
        fprintf(stderr, "Failed to mount PFS3 volume\n");
        return 1;
    }

    printf("Mounted volume '%s'\n", vol->name);

    /* Check if C directory exists */
    struct pfs3_fileinfo info;
    uint32_t c_anode = 0;

    if (pfs3_lookup(vol, ANODE_ROOTDIR, "C", &info) == 0) {
        printf("Directory 'C' already exists (anode %u)\n", info.anode);
        c_anode = info.anode;
    } else {
        printf("Creating directory 'C'...\n");
        int ret = pfs3_create_entry(vol, ANODE_ROOTDIR, "C", ST_USERDIR, &c_anode);
        if (ret < 0) {
            fprintf(stderr, "Failed to create directory C: %d\n", ret);
            pfs3_unmount(vol);
            return 1;
        }
        printf("Created directory 'C' with anode %u\n", c_anode);
    }

    /* Create test.txt in C directory */
    printf("Creating file 'C/test.txt'...\n");
    uint32_t file_anode = 0;

    /* Check if file already exists */
    if (pfs3_lookup(vol, c_anode, "test.txt", &info) == 0) {
        printf("File already exists, will overwrite\n");
        file_anode = info.anode;
    } else {
        int ret = pfs3_create_entry(vol, c_anode, "test.txt", ST_FILE, &file_anode);
        if (ret < 0) {
            fprintf(stderr, "Failed to create file: %d\n", ret);
            pfs3_unmount(vol);
            return 1;
        }
        /* Look up to get dir_block/entry_offset for updating later */
        if (pfs3_lookup(vol, c_anode, "test.txt", &info) != 0) {
            fprintf(stderr, "Failed to look up created file\n");
            pfs3_unmount(vol);
            return 1;
        }
    }
    printf("File anode: %u\n", file_anode);

    /* Write content */
    const char *content = "This actually worked\n";
    uint64_t file_size = info.size;  /* Start with existing size */
    ssize_t written = pfs3_write_file(vol, file_anode, &file_size, content, strlen(content), 0);

    if (written < 0) {
        fprintf(stderr, "Failed to write file: %zd\n", written);
        pfs3_unmount(vol);
        return 1;
    }

    printf("Wrote %zd bytes to file\n", written);

    /* Update directory entry with new size */
    info.size = file_size;
    pfs3_update_entry(vol, &info);

    /* Sync and unmount */
    printf("Syncing...\n");
    pfs3_sync(vol);

    printf("Unmounting...\n");
    pfs3_unmount(vol);

    printf("Done! File 'C/test.txt' created with content: %s", content);
    return 0;
}
