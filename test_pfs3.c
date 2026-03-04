/*
 * PFS3 Filesystem Library Test Program
 *
 * Tests the PFS3 library without requiring FUSE mounts.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include "pfs3.h"

#define TEST_IMAGE "/tmp/pfs3test.hdf"

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) do { \
    printf("Test: %s... ", name); \
    tests_run++; \
} while(0)

#define PASS() do { \
    printf("PASS\n"); \
    tests_passed++; \
} while(0)

#define FAIL(msg) do { \
    printf("FAIL: %s\n", msg); \
} while(0)

/* Callback for counting directory entries */
struct dir_count_data {
    int count;
    char names[10][FNSIZE + 1];
};

static int count_callback(const struct pfs3_fileinfo *info, void *data)
{
    struct dir_count_data *dc = data;
    if (dc->count < 10) {
        strncpy(dc->names[dc->count], info->name, FNSIZE);
        dc->names[dc->count][FNSIZE] = '\0';
    }
    dc->count++;
    return 0;
}

int main(int argc, char *argv[])
{
    const char *image = (argc > 1) ? argv[1] : TEST_IMAGE;

    printf("PFS3 Library Test Suite\n");
    printf("=======================\n\n");
    printf("Test image: %s\n\n", image);

    /* Test 1: Mount volume */
    TEST("Mount volume");
    struct pfs3_volume *vol = pfs3_mount(image, 0, false);
    if (!vol) {
        FAIL("Failed to mount volume");
        return 1;
    }
    printf("Volume: '%s', blocks_free=%u, reserved_free=%u\n",
           vol->name, vol->alloc.blocks_free, vol->alloc.reserved_free);
    PASS();

    /* Test 2: Read root directory */
    TEST("Read root directory");
    struct dir_count_data dc = {0};
    int ret = pfs3_readdir(vol, ANODE_ROOTDIR, count_callback, &dc);
    if (ret < 0) {
        printf("Error: %d\n", ret);
        FAIL("Failed to read root directory");
    } else {
        printf("Found %d entries in root directory\n", dc.count);
        PASS();
    }

    /* Test 3: Create a file */
    TEST("Create file 'test.txt'");
    uint32_t file_anode = 0;
    ret = pfs3_create_entry(vol, ANODE_ROOTDIR, "test.txt", ST_FILE, &file_anode);
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to create file");
    } else {
        printf("Created with anode: %u\n", file_anode);
        PASS();
    }

    /* Test 4: Lookup created file */
    TEST("Lookup created file");
    struct pfs3_fileinfo info;
    ret = pfs3_lookup(vol, ANODE_ROOTDIR, "test.txt", &info);
    if (ret < 0) {
        printf("Error: %d\n", ret);
        FAIL("File not found after creation");
    } else {
        printf("Found: anode=%u, type=%d, size=%lu\n", info.anode, info.type, info.size);
        PASS();
    }

    /* Test 5: Write data to file */
    TEST("Write data to file");
    const char *test_data = "Hello, PFS3 World! This is a test of the write functionality.";
    size_t data_len = strlen(test_data);
    uint64_t file_size = 0;
    ssize_t written = pfs3_write_file(vol, file_anode, &file_size, test_data, data_len, 0);
    if (written < 0) {
        printf("Error code: %zd\n", written);
        FAIL("Failed to write data");
    } else if ((size_t)written != data_len) {
        printf("Only wrote %zd of %zu bytes\n", written, data_len);
        FAIL("Incomplete write");
    } else {
        printf("Wrote %zd bytes, new size=%lu\n", written, file_size);
        PASS();
    }

    /* Test 6: Read data back */
    TEST("Read data back");
    char read_buf[256] = {0};
    ssize_t read_len = pfs3_read_file(vol, file_anode, file_size, read_buf, sizeof(read_buf), 0);
    if (read_len < 0) {
        printf("Error code: %zd\n", read_len);
        FAIL("Failed to read data");
    } else if ((size_t)read_len != data_len) {
        printf("Read %zd bytes, expected %zu\n", read_len, data_len);
        FAIL("Incorrect read length");
    } else if (memcmp(read_buf, test_data, data_len) != 0) {
        printf("Data mismatch!\n");
        printf("Expected: '%s'\n", test_data);
        printf("Got:      '%s'\n", read_buf);
        FAIL("Data corruption");
    } else {
        printf("Data verified OK\n");
        PASS();
    }

    /* Test 7: Create a directory */
    TEST("Create directory 'subdir'");
    uint32_t dir_anode = 0;
    ret = pfs3_create_entry(vol, ANODE_ROOTDIR, "subdir", ST_USERDIR, &dir_anode);
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to create directory");
    } else {
        printf("Created with anode: %u\n", dir_anode);
        PASS();
    }

    /* Test 8: Lookup directory */
    TEST("Lookup created directory");
    ret = pfs3_lookup(vol, ANODE_ROOTDIR, "subdir", &info);
    if (ret < 0) {
        printf("Error: %d\n", ret);
        FAIL("Directory not found after creation");
    } else {
        printf("Found: anode=%u, type=%d\n", info.anode, info.type);
        PASS();
    }

    /* Test 9: Create file in subdirectory */
    TEST("Create file 'subdir/nested.txt'");
    uint32_t nested_anode = 0;
    ret = pfs3_create_entry(vol, dir_anode, "nested.txt", ST_FILE, &nested_anode);
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to create nested file");
    } else {
        printf("Created with anode: %u\n", nested_anode);
        PASS();
    }

    /* Test 10: Count root directory entries */
    TEST("Count root directory entries");
    memset(&dc, 0, sizeof(dc));
    ret = pfs3_readdir(vol, ANODE_ROOTDIR, count_callback, &dc);
    if (ret < 0 || dc.count != 2) {
        printf("Expected 2 entries, found %d (ret=%d)\n", dc.count, ret);
        FAIL("Wrong entry count");
    } else {
        printf("Found %d entries: '%s', '%s'\n", dc.count, dc.names[0], dc.names[1]);
        PASS();
    }

    /* Test 11: Truncate file */
    TEST("Truncate file to 10 bytes");
    ret = pfs3_truncate_file(vol, file_anode, &file_size, 10);
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to truncate file");
    } else {
        printf("New size: %lu\n", file_size);
        PASS();
    }

    /* Test 12: Verify truncated content */
    TEST("Verify truncated file content");
    memset(read_buf, 0, sizeof(read_buf));
    read_len = pfs3_read_file(vol, file_anode, file_size, read_buf, sizeof(read_buf), 0);
    if (read_len != 10) {
        printf("Expected 10 bytes, read %zd\n", read_len);
        FAIL("Wrong read length");
    } else if (memcmp(read_buf, "Hello, PFS", 10) != 0) {
        printf("Data mismatch: '%s'\n", read_buf);
        FAIL("Wrong content");
    } else {
        printf("Content OK: '%.10s'\n", read_buf);
        PASS();
    }

    /* Test 13: Sync filesystem */
    TEST("Sync filesystem");
    ret = pfs3_sync(vol);
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to sync");
    } else {
        PASS();
    }

    /* Test 14: Remove nested file */
    TEST("Remove 'subdir/nested.txt'");
    ret = pfs3_remove_entry(vol, dir_anode, "nested.txt");
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to remove nested file");
    } else {
        PASS();
    }

    /* Test 15: Remove file */
    TEST("Remove 'test.txt'");
    ret = pfs3_remove_entry(vol, ANODE_ROOTDIR, "test.txt");
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to remove file");
    } else {
        PASS();
    }

    /* Test 16: Verify file removed */
    TEST("Verify file removed");
    ret = pfs3_lookup(vol, ANODE_ROOTDIR, "test.txt", &info);
    if (ret == 0) {
        FAIL("File still exists after removal");
    } else {
        printf("File correctly removed (ret=%d)\n", ret);
        PASS();
    }

    /* Test 17: Remove directory */
    TEST("Remove 'subdir'");
    ret = pfs3_remove_entry(vol, ANODE_ROOTDIR, "subdir");
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to remove directory");
    } else {
        PASS();
    }

    /* Test 18: Final root directory check */
    TEST("Verify root directory empty");
    memset(&dc, 0, sizeof(dc));
    ret = pfs3_readdir(vol, ANODE_ROOTDIR, count_callback, &dc);
    if (ret < 0 || dc.count != 0) {
        printf("Expected 0 entries, found %d\n", dc.count);
        FAIL("Directory not empty");
    } else {
        PASS();
    }

    /* Test 19: Final sync */
    TEST("Final sync");
    ret = pfs3_sync(vol);
    if (ret < 0) {
        printf("Error code: %d\n", ret);
        FAIL("Failed to sync");
    } else {
        PASS();
    }

    /* Unmount */
    pfs3_unmount(vol);

    printf("\n=======================\n");
    printf("Results: %d/%d tests passed\n", tests_passed, tests_run);

    return (tests_passed == tests_run) ? 0 : 1;
}
