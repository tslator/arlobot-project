/* test_nvm_file.c — Unity suite for the sim file-NVRAM adapter: the
 * nvram-blob-v0 §9 file policy (T15) plus row read/write/erase
 * semantics, bounds, and the ports/nvm.h global delegation.
 *
 * Assumptions: the sim runs as an ordinary user that owns its state
 * directory (no privilege elevation is assumed), and symlinks at the
 * NVRAM path are refused outright rather than resolved.
 */
#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "nvm_file.h"
#include "unity.h"

static char g_dir[] = "/tmp/arlonvmXXXXXX";
static char g_path[512];

void setUp(void) {
    /* mkdtemp rewrites the template in place — restore it every test. */
    strcpy(g_dir, "/tmp/arlonvmXXXXXX");
    if (mkdtemp(g_dir) == NULL) {
        TEST_FAIL_MESSAGE("mkdtemp failed");
    }
    snprintf(g_path, sizeof g_path, "%s/nvm.bin", g_dir);
}

void tearDown(void) {
    unlink(g_path);
    rmdir(g_dir);
}

/* Create a backing file of exactly `size` bytes filled with `fill`. */
static void plant_file(const char *path, long size, uint8_t fill) {
    FILE *f = fopen(path, "wb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, "plant fopen failed");
    if (size > 0) {
        uint8_t *buf = malloc((size_t)size);
        TEST_ASSERT_NOT_NULL_MESSAGE(buf, "plant malloc failed");
        memset(buf, fill, (size_t)size);
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)size, (int)fwrite(buf, 1, (size_t)size, f),
                                      "plant write");
        free(buf);
    }
    fclose(f);
}

/* Returns the file's size in bytes; fails the test if stat fails. */
static long file_size(const char *path) {
    struct stat st;
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, stat(path, &st), "stat failed");
    return (long)st.st_size;
}

/* Reads the whole file into buf[0..len); fails the test on any short
 * read or open error. Used to checksum files the adapter must not touch. */
static void read_bytes(const char *path, uint8_t *buf, size_t len) {
    FILE *f = fopen(path, "rb");
    TEST_ASSERT_NOT_NULL_MESSAGE(f, "checksum read failed");
    TEST_ASSERT_EQUAL_INT_MESSAGE((int)len, (int)fread(buf, 1, len, f), "checksum short read");
    fclose(f);
}

/* Fills buf[0..len) with a deterministic pattern (seed + 7 per byte) so
 * offset and byte-swap bugs show up as mismatches. */
static void fill_pattern(uint8_t *buf, size_t len, uint8_t seed) {
    for (size_t i = 0; i < len; i++) {
        buf[i] = (uint8_t)(seed + i * 7U);
    }
}

/* T15 (1): missing file -> created, exactly 2048 B, filled 0x00. */
void test_missing_file_created_zero_filled(void) {
    nvm_file_t n;
    const char *err = NULL;
    uint8_t buf[NVM_SIZE];

    TEST_ASSERT_EQUAL_INT_MESSAGE(NVM_FILE_OK, nvm_file_open(&n, g_path, &err), "open must create");
    TEST_ASSERT_NULL(err);
    TEST_ASSERT_EQUAL_INT((int)NVM_SIZE, (int)file_size(g_path));

    /* The created content must read back as all 0x00 (PSoC erased state). */
    TEST_ASSERT_TRUE(nvm_file_read(&n, 0, buf, NVM_SIZE));
    for (uint32_t i = 0; i < NVM_SIZE; i++) {
        TEST_ASSERT_EQUAL_UINT8_MESSAGE(0, buf[i], "created file must be 0x00-filled");
    }
    nvm_file_close(&n);
}

/* T15 (2): wrong-size file -> refuse start, clear error, file untouched. */
void test_wrong_size_refuses_start(void) {
    static const long sizes[] = {0, 16, 1000, 2047, 2049, 4096};
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        nvm_file_t n;
        const char *err = NULL;
        plant_file(g_path, sizes[i], 0xA5);
        TEST_ASSERT_EQUAL_INT_MESSAGE(NVM_FILE_ERR_SIZE, nvm_file_open(&n, g_path, &err),
                                      "wrong-size file must refuse start");
        TEST_ASSERT_NOT_NULL_MESSAGE(err, "refusal must carry a clear message");
        TEST_ASSERT_EQUAL_INT((int)sizes[i], (int)file_size(g_path)); /* never truncated */
        nvm_file_close(&n); /* fd already -1; close must be safe */
        unlink(g_path);
    }
}

/* T15 (3): existing 2048 B file used as-is (planted fixture survives). */
void test_existing_file_used_as_is(void) {
    nvm_file_t n;
    const char *err = NULL;
    uint8_t want[NVM_SIZE];
    uint8_t got[NVM_SIZE];

    fill_pattern(want, NVM_SIZE, 0x11);
    plant_file(g_path, NVM_SIZE, 0x00);
    {
        FILE *f = fopen(g_path, "r+b");
        TEST_ASSERT_NOT_NULL(f);
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)NVM_SIZE, (int)fwrite(want, 1, NVM_SIZE, f),
                                      "plant write");
        fclose(f);
    }

    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, &err));
    TEST_ASSERT_TRUE(nvm_file_read(&n, 0, got, NVM_SIZE));
    TEST_ASSERT_EQUAL_UINT8_ARRAY_MESSAGE(want, got, NVM_SIZE, "fixture content must survive");
    nvm_file_close(&n);

    /* Reopen: still byte-identical (adapter never rewrites on open). */
    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, &err));
    TEST_ASSERT_TRUE(nvm_file_read(&n, 0, got, NVM_SIZE));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(want, got, NVM_SIZE);
    nvm_file_close(&n);
}

/* Row writes at identical offsets read back byte-exact, incl. mid-store. */
void test_row_write_read_roundtrip(void) {
    nvm_file_t n;
    const char *err = NULL;
    uint8_t want[3 * NVM_ROW_SIZE];
    uint8_t got[3 * NVM_ROW_SIZE];
    const uint16_t off = 10U * NVM_ROW_SIZE; /* mid-store, row-aligned */

    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, &err));
    fill_pattern(want, sizeof want, 0x40);
    TEST_ASSERT_TRUE(nvm_file_write_rows(&n, off, want, 3));
    TEST_ASSERT_TRUE(nvm_file_read(&n, off, got, sizeof got));
    TEST_ASSERT_EQUAL_UINT8_ARRAY_MESSAGE(want, got, sizeof got, "row roundtrip mismatch");

    /* Byte-granular read at an unaligned offset inside the written rows. */
    uint8_t b;
    TEST_ASSERT_TRUE(nvm_file_read(&n, (uint16_t)(off + 5), &b, 1));
    TEST_ASSERT_EQUAL_UINT8(want[5], b);

    /* Full-store write covers every row. */
    uint8_t all[NVM_SIZE];
    fill_pattern(all, NVM_SIZE, 0x77);
    TEST_ASSERT_TRUE(nvm_file_write_rows(&n, 0, all, NVM_NUM_ROWS));
    TEST_ASSERT_TRUE(nvm_file_read(&n, off, got, sizeof got)); /* spot region intact */
    TEST_ASSERT_EQUAL_UINT8_ARRAY_MESSAGE(all + off, got, sizeof got, "full-store write mismatch");
    nvm_file_close(&n);
}

/* Bounds + alignment contract on all three operations. */
void test_bounds_and_alignment_rejected(void) {
    nvm_file_t n;
    const char *err = NULL;
    uint8_t buf[64];

    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, &err));

    /* read: off+len past the end rejected; zero-length accepted. */
    TEST_ASSERT_FALSE(nvm_file_read(&n, (uint16_t)(NVM_SIZE - 4), buf, 8));
    TEST_ASSERT_EQUAL_INT(ERANGE, errno);
    TEST_ASSERT_TRUE(nvm_file_read(&n, 0, buf, 0));
    TEST_ASSERT_FALSE(nvm_file_read(&n, 0, NULL, 4));

    /* write_rows: unaligned offset, row-count overflow, zero rows. */
    TEST_ASSERT_FALSE(nvm_file_write_rows(&n, 5, buf, 1));
    TEST_ASSERT_EQUAL_INT(EINVAL, errno);
    TEST_ASSERT_FALSE(nvm_file_write_rows(&n, 0, buf, NVM_NUM_ROWS + 1));
    TEST_ASSERT_EQUAL_INT(ERANGE, errno);
    TEST_ASSERT_FALSE(nvm_file_write_rows(&n, (uint16_t)(NVM_SIZE - 8), buf, 1));
    TEST_ASSERT_TRUE(nvm_file_write_rows(&n, 0, buf, 0));

    /* erase_rows: same alignment/bounds rules. */
    TEST_ASSERT_FALSE(nvm_file_erase_rows(&n, 3, 1));
    TEST_ASSERT_EQUAL_INT(EINVAL, errno);
    TEST_ASSERT_FALSE(nvm_file_erase_rows(&n, 0, NVM_NUM_ROWS + 1));
    TEST_ASSERT_EQUAL_INT(ERANGE, errno);
    TEST_ASSERT_TRUE(nvm_file_erase_rows(&n, 0, 0));

    /* A rejected write must not have modified the store. */
    uint8_t probe;
    TEST_ASSERT_TRUE(nvm_file_read(&n, 0, &probe, 1));
    TEST_ASSERT_EQUAL_UINT8(0x00, probe);
    nvm_file_close(&n);
}

void test_read_reports_unexpected_eof(void) {
    nvm_file_t n;
    uint8_t buf[8];

    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, NULL));
    TEST_ASSERT_EQUAL_INT(0, ftruncate(n.fd, 4));
    TEST_ASSERT_FALSE(nvm_file_read(&n, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(EIO, errno);
    nvm_file_close(&n);
}

void test_read_only_file_rejects_writes_and_erases(void) {
    nvm_file_t n;
    uint8_t buf[NVM_ROW_SIZE];

    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, NULL));
    memset(buf, 0x5A, sizeof buf);
    TEST_ASSERT_TRUE(nvm_file_write_rows(&n, 0, buf, 1));
    nvm_file_close(&n);
    n.fd = open(g_path, O_RDONLY);
    TEST_ASSERT_TRUE(n.fd >= 0);

    memset(buf, 0xA5, sizeof buf);
    TEST_ASSERT_FALSE(nvm_file_write_rows(&n, 0, buf, 1));
    TEST_ASSERT_EQUAL_INT(EBADF, errno);
    TEST_ASSERT_FALSE(nvm_file_erase_rows(&n, 0, 1));
    TEST_ASSERT_EQUAL_INT(EBADF, errno);
    TEST_ASSERT_TRUE(nvm_file_read(&n, 0, buf, sizeof buf));
    for (size_t i = 0; i < sizeof buf; i++) {
        TEST_ASSERT_EQUAL_UINT8(0x5A, buf[i]);
    }
    nvm_file_close(&n);
}

void test_closed_instance_rejects_operations(void) {
    nvm_file_t n = {-1};
    uint8_t buf[NVM_ROW_SIZE] = {0};

    TEST_ASSERT_FALSE(nvm_file_read(&n, 0, buf, sizeof buf));
    TEST_ASSERT_EQUAL_INT(EINVAL, errno);
    TEST_ASSERT_FALSE(nvm_file_write_rows(&n, 0, buf, 1));
    TEST_ASSERT_EQUAL_INT(EINVAL, errno);
    TEST_ASSERT_FALSE(nvm_file_erase_rows(&n, 0, 1));
    TEST_ASSERT_EQUAL_INT(EINVAL, errno);
}

/* erase_rows fills exactly the requested rows with 0x00. */
void test_erase_rows_zero_fills(void) {
    nvm_file_t n;
    const char *err = NULL;
    uint8_t all[NVM_SIZE];
    uint8_t got[NVM_ROW_SIZE];
    const uint16_t row = 40U;

    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, &err));
    TEST_ASSERT_TRUE(nvm_file_write_rows(&n, 0, memset(all, 0xFF, NVM_SIZE), NVM_NUM_ROWS));

    TEST_ASSERT_TRUE(nvm_file_erase_rows(&n, (uint16_t)(row * NVM_ROW_SIZE), 2));

    TEST_ASSERT_TRUE(nvm_file_read(&n, (uint16_t)(row * NVM_ROW_SIZE), got, NVM_ROW_SIZE));
    for (uint32_t i = 0; i < NVM_ROW_SIZE; i++) {
        TEST_ASSERT_EQUAL_UINT8(0x00, got[i]);
    }
    TEST_ASSERT_TRUE(nvm_file_read(&n, (uint16_t)((row + 1U) * NVM_ROW_SIZE), got, NVM_ROW_SIZE));
    for (uint32_t i = 0; i < NVM_ROW_SIZE; i++) {
        TEST_ASSERT_EQUAL_UINT8(0x00, got[i]);
    }
    /* Neighbours untouched: row before and after the erased pair. */
    TEST_ASSERT_TRUE(nvm_file_read(&n, (uint16_t)((row - 1U) * NVM_ROW_SIZE), got, NVM_ROW_SIZE));
    TEST_ASSERT_EQUAL_UINT8(0xFF, got[0]);
    TEST_ASSERT_TRUE(nvm_file_read(&n, (uint16_t)((row + 2U) * NVM_ROW_SIZE), got, NVM_ROW_SIZE));
    TEST_ASSERT_EQUAL_UINT8(0xFF, got[0]);
    nvm_file_close(&n);
}

/* ports/nvm.h globals delegate to the activated instance, fail closed. */
void test_globals_delegate_to_activated(void) {
    nvm_file_t n;
    const char *err = NULL;
    uint8_t buf[NVM_ROW_SIZE];

    /* Unbound: globals fail closed (nothing silently hits a wrong store). */
    nvm_file_activate(NULL);
    TEST_ASSERT_FALSE(nvm_read(0, buf, NVM_ROW_SIZE));
    TEST_ASSERT_EQUAL_INT(ENODEV, errno);
    TEST_ASSERT_FALSE(nvm_write_rows(0, buf, 1));
    TEST_ASSERT_FALSE(nvm_erase_rows(0, 1));

    TEST_ASSERT_EQUAL_INT(NVM_FILE_OK, nvm_file_open(&n, g_path, &err));
    nvm_file_activate(&n);
    fill_pattern(buf, NVM_ROW_SIZE, 0x20);
    TEST_ASSERT_TRUE(nvm_write_rows(0, buf, 1));
    uint8_t got[NVM_ROW_SIZE];
    TEST_ASSERT_TRUE(nvm_read(0, got, NVM_ROW_SIZE));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(buf, got, NVM_ROW_SIZE);
    TEST_ASSERT_TRUE(nvm_erase_rows(0, 1));
    TEST_ASSERT_TRUE(nvm_read(0, got, NVM_ROW_SIZE));
    TEST_ASSERT_EQUAL_UINT8(0x00, got[0]);

    nvm_file_activate(NULL);
    nvm_file_close(&n);
}

/* Symlink policy: a symlink planted at the NVRAM path is refused with
 * NVM_FILE_ERR_OPEN (ELOOP), never followed; the target stays a regular
 * file, byte-for-byte unchanged. */
void test_symlink_to_external_target_refused(void) {
    char target[512];
    snprintf(target, sizeof target, "%s/external_target.bin", g_dir);
    nvm_file_t n;
    const char *err = NULL;
    uint8_t want[NVM_SIZE];
    uint8_t got[NVM_SIZE];
    struct stat st;

    fill_pattern(want, NVM_SIZE, 0xC3);
    plant_file(target, NVM_SIZE, 0x00);
    {
        FILE *f = fopen(target, "r+b");
        TEST_ASSERT_NOT_NULL(f);
        TEST_ASSERT_EQUAL_INT_MESSAGE((int)NVM_SIZE, (int)fwrite(want, 1, NVM_SIZE, f),
                                      "target plant write");
        fclose(f);
    }
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, symlink(target, g_path), "symlink setup failed");

    TEST_ASSERT_EQUAL_INT_MESSAGE(NVM_FILE_ERR_OPEN, nvm_file_open(&n, g_path, &err),
                                  "symlink at the NVRAM path must be refused");
    nvm_file_close(&n); /* fd already -1; close must be safe */

    /* The target must be untouched: still a regular file, same bytes. */
    TEST_ASSERT_EQUAL_INT(0, stat(target, &st));
    TEST_ASSERT_TRUE_MESSAGE(S_ISREG(st.st_mode), "target must remain a regular file");
    read_bytes(target, got, NVM_SIZE);
    TEST_ASSERT_EQUAL_UINT8_ARRAY_MESSAGE(want, got, NVM_SIZE, "symlink target content changed");
    unlink(target);
}

/* Same refusal for a wrong-size target: ELOOP fires before any size
 * check, so the error is ERR_OPEN (not ERR_SIZE) and the target is intact. */
void test_symlink_to_wrong_size_target_refused(void) {
    char target[512];
    snprintf(target, sizeof target, "%s/short_target.bin", g_dir);
    nvm_file_t n;
    const char *err = NULL;

    plant_file(target, 16, 0x5A);
    TEST_ASSERT_EQUAL_INT_MESSAGE(0, symlink(target, g_path), "symlink setup failed");

    TEST_ASSERT_EQUAL_INT_MESSAGE(NVM_FILE_ERR_OPEN, nvm_file_open(&n, g_path, &err),
                                  "symlink must be refused before any size check");
    nvm_file_close(&n);
    TEST_ASSERT_EQUAL_INT_MESSAGE(16, (int)file_size(target), "symlink target must be untouched");
    unlink(target);
}

/* Newly created backing files are owner-only: with the umask pinned at
 * 0022, the created file must carry exactly the 0600 owner-rw bits and
 * no group/other bits (umask can only remove bits from the requested
 * mode, so pinning it makes the check deterministic). */
void test_created_file_is_owner_only(void) {
    mode_t old_mask = umask(0022);
    nvm_file_t n;
    const char *err = NULL;
    struct stat st;

    TEST_ASSERT_EQUAL_INT_MESSAGE(NVM_FILE_OK, nvm_file_open(&n, g_path, &err), "open must create");
    TEST_ASSERT_EQUAL_INT(0, stat(g_path, &st));
    umask(old_mask);

    TEST_ASSERT_EQUAL_INT_MESSAGE(0, (int)(st.st_mode & 0077),
                                  "created file must have no group/other bits");
    TEST_ASSERT_EQUAL_INT_MESSAGE(0600, (int)(st.st_mode & 0600), "created file must be owner-rw");
    nvm_file_close(&n);
}

/* Unity already defines RUN_TEST; use our own name to avoid the clash. */
#define RUN_CASE(t) UnityDefaultTestRun(t, #t, __LINE__)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0); /* keep the run log when a crash kills the pipe buffer */
    UNITY_BEGIN();
    RUN_CASE(test_missing_file_created_zero_filled);
    RUN_CASE(test_wrong_size_refuses_start);
    RUN_CASE(test_existing_file_used_as_is);
    RUN_CASE(test_row_write_read_roundtrip);
    RUN_CASE(test_bounds_and_alignment_rejected);
    RUN_CASE(test_read_reports_unexpected_eof);
    RUN_CASE(test_read_only_file_rejects_writes_and_erases);
    RUN_CASE(test_closed_instance_rejects_operations);
    RUN_CASE(test_erase_rows_zero_fills);
    RUN_CASE(test_globals_delegate_to_activated);
    RUN_CASE(test_symlink_to_external_target_refused);
    RUN_CASE(test_symlink_to_wrong_size_target_refused);
    RUN_CASE(test_created_file_is_owner_only);
    return (int)UNITY_END();
}
