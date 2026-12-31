/* adapters/sim/nvm_file.c — Linux sim NVRAM adapter over a 2048 B file
 * (nvram-blob-v0 §9 policy).
 *
 * Adapters may use libc/POSIX (the core libm-free discipline applies
 * to arlobot_core only). All file access is pread/pwrite at offsets
 * identical to the PSoC EEPROM map; erase fills 0x00 (PSoC erased state).
 */
#define _POSIX_C_SOURCE 200809L

#include "nvm_file.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "wdt.h" /* sim WDT monitor: the target of nvm_wdt_feed below */

/* Complete a read (is_read) or write (!is_read) across short transfers
 * and EINTR; off is the absolute file offset. Returns the full
 * count only when every byte moved, else -1 with errno set. */
static ssize_t transfer_all(int fd, void *buf, size_t len, bool is_read, off_t off) {
    unsigned char *p = (unsigned char *)buf;
    size_t done = 0;
    while (done < len) {
        ssize_t n = is_read ? pread(fd, p + done, len - done, off + (off_t)done)
                            : pwrite(fd, p + done, len - done, off + (off_t)done);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            return -1;
        }
        if (n == 0) {
            errno = EIO; /* unexpected EOF on read / ENOSPC-class on write */
            return -1;
        }
        done += (size_t)n;
    }
    return (ssize_t)done;
}

nvm_file_status_t nvm_file_open(nvm_file_t *n, const char *path, const char **err) {
    struct stat st;
    int fd;
    static const char msg_size[] =
        "file exists but is not exactly 2048 bytes (refusing to truncate or recreate)";
    static const char msg_open[] = "cannot open or create backing file";

    n->fd = -1;
    if (err != NULL) {
        *err = NULL;
    }

    /* Policy: refuse symlinks outright (O_NOFOLLOW -> ELOOP flows into
     * the open error path) so the adapter never reads or writes through
     * a planted link, and create owner-only files (0600; umask can only
     * remove bits, so the result is at most owner-rw). */
    fd = open(path, O_RDWR | O_NOFOLLOW);
    if (fd < 0 && errno == ENOENT) {
        /* Missing file -> create, filled 0x00 (nvram §9). */
        static const uint8_t zeros[NVM_SIZE];
        fd = open(path, O_RDWR | O_CREAT | O_EXCL, 0600);
        if (fd < 0) {
            if (err != NULL) {
                *err = msg_open;
            }
            return NVM_FILE_ERR_OPEN;
        }
        if (transfer_all(fd, (void *)zeros, NVM_SIZE, false, 0) != (ssize_t)NVM_SIZE) {
            int saved = errno;
            close(fd);
            errno = saved;
            if (err != NULL) {
                *err = msg_open;
            }
            return NVM_FILE_ERR_OPEN;
        }
        n->fd = fd;
        return NVM_FILE_OK;
    }
    if (fd < 0) {
        if (err != NULL) {
            *err = msg_open;
        }
        return NVM_FILE_ERR_OPEN;
    }

    if (fstat(fd, &st) != 0) {
        int saved = errno;
        close(fd);
        errno = saved;
        if (err != NULL) {
            *err = msg_open;
        }
        return NVM_FILE_ERR_OPEN;
    }
    if (st.st_size != (off_t)NVM_SIZE) {
        /* Wrong size -> refuse to start; never truncate/recreate (§9). */
        close(fd);
        if (err != NULL) {
            *err = msg_size;
        }
        return NVM_FILE_ERR_SIZE;
    }

    n->fd = fd;
    return NVM_FILE_OK;
}

void nvm_file_close(nvm_file_t *n) {
    if (n->fd >= 0) {
        close(n->fd);
        n->fd = -1;
    }
}

bool nvm_file_read(nvm_file_t *n, uint16_t off, uint8_t *buf, uint16_t len) {
    if (n == NULL || n->fd < 0 || buf == NULL) {
        errno = EINVAL;
        return false;
    }
    if ((uint32_t)off + (uint32_t)len > (uint32_t)NVM_SIZE) {
        errno = ERANGE;
        return false;
    }
    if (len == 0U) {
        return true;
    }
    return transfer_all(n->fd, buf, (size_t)len, true, (off_t)off) == (ssize_t)len;
}

bool nvm_file_write_rows(nvm_file_t *n, uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    if (n == NULL || n->fd < 0 || buf == NULL) {
        errno = EINVAL;
        return false;
    }
    if ((uint32_t)off % NVM_ROW_SIZE != 0U) {
        errno = EINVAL; /* row-aligned writes only (PSoC row granularity) */
        return false;
    }
    if ((uint32_t)off + (uint32_t)n_rows * NVM_ROW_SIZE > (uint32_t)NVM_SIZE) {
        errno = ERANGE;
        return false;
    }
    if (n_rows == 0U) {
        return true;
    }
    return transfer_all(n->fd, (void *)(uintptr_t)buf, (size_t)n_rows * NVM_ROW_SIZE, false,
                        (off_t)off) == (ssize_t)(n_rows * NVM_ROW_SIZE);
}

bool nvm_file_erase_rows(nvm_file_t *n, uint16_t off, uint16_t n_rows) {
    static const uint8_t zero_row[NVM_ROW_SIZE];
    uint16_t i;

    if (n == NULL || n->fd < 0) {
        errno = EINVAL;
        return false;
    }
    if ((uint32_t)off % NVM_ROW_SIZE != 0U) {
        errno = EINVAL;
        return false;
    }
    if ((uint32_t)off + (uint32_t)n_rows * NVM_ROW_SIZE > (uint32_t)NVM_SIZE) {
        errno = ERANGE;
        return false;
    }
    for (i = 0U; i < n_rows; i++) {
        if (transfer_all(n->fd, (void *)zero_row, NVM_ROW_SIZE, false,
                         (off_t)(off + (uint16_t)(i * NVM_ROW_SIZE))) != (ssize_t)NVM_ROW_SIZE) {
            return false;
        }
    }
    return true;
}

/* ---- ports/nvm.h globals: delegate to the activated instance ---------- */

static nvm_file_t *g_nvm_active;

void nvm_file_activate(nvm_file_t *n) {
    g_nvm_active = n;
}

bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len) {
    if (g_nvm_active == NULL) {
        errno = ENODEV;
        return false;
    }
    return nvm_file_read(g_nvm_active, off, buf, len);
}

bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows) {
    if (g_nvm_active == NULL) {
        errno = ENODEV;
        return false;
    }
    return nvm_file_write_rows(g_nvm_active, off, buf, n_rows);
}

bool nvm_erase_rows(uint16_t off, uint16_t n_rows) {
    if (g_nvm_active == NULL) {
        errno = ENODEV;
        return false;
    }
    return nvm_file_erase_rows(g_nvm_active, off, n_rows);
}

/* ports/nvm.h watchdog feed (arlobot-thlj.2): the sim's WDT monitor is the
 * target of the port feed, so the core's default-ops binding (ops == NULL)
 * feeds between rows just like the sim binary's injected ops table does. */
void nvm_wdt_feed(void) {
    wdt_feed();
}
