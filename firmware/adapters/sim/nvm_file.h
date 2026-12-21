/* adapters/sim/nvm_file.h — Linux sim NVRAM adapter over a 2048 B file
 * (nvram-blob-v0 §9 policy; bead arlobot-v71.1.2, S1-ii).
 *
 * File policy (nvram §9, repo-plan §3.1 sim binary contract):
 *   - backing file is exactly NVM_SIZE (2048) bytes;
 *   - missing file  -> created, filled 0x00 (PSoC factory/erased state);
 *   - existing 2048 B file -> used as-is (lets tests plant corrupt blobs);
 *   - wrong size    -> refuse to start with a clear error; the file is
 *                      NEVER truncated or recreated (protects planted
 *                      fixtures and surfaces operator mistakes).
 * Access is pread/pwrite at offsets identical to the PSoC EEPROM map.
 *
 * The context API (nvm_file_*) is the testable surface; the ports/nvm.h
 * globals (nvm_read/nvm_write_rows/nvm_erase_rows) delegate to the last
 * activated instance, mirroring how a target binds one NVM per process.
 */
#ifndef ARLO_SIM_NVM_FILE_H
#define ARLO_SIM_NVM_FILE_H

#include <stdbool.h>
#include <stdint.h>

#include "nvm.h" /* ports/nvm.h geometry constants + globals */

typedef struct {
    int fd; /* -1 when closed */
} nvm_file_t;

typedef enum {
    NVM_FILE_OK = 0,
    NVM_FILE_ERR_OPEN = 1, /* open/create/IO failure; errno carries detail */
    NVM_FILE_ERR_SIZE = 2  /* existing file is not exactly NVM_SIZE bytes */
} nvm_file_status_t;

/* Open (and apply the §9 policy to) the backing file at path. On success
 * n->fd is usable; on failure *err points to a static, human-readable
 * message (never NULL when a status != NVM_FILE_OK is returned). */
nvm_file_status_t nvm_file_open(nvm_file_t *n, const char *path, const char **err);

void nvm_file_close(nvm_file_t *n);

/* Row-granular operations (same contracts as the ports/nvm.h globals). */
bool nvm_file_read(nvm_file_t *n, uint16_t off, uint8_t *buf, uint16_t len);
bool nvm_file_write_rows(nvm_file_t *n, uint16_t off, const uint8_t *buf, uint16_t n_rows);
bool nvm_file_erase_rows(nvm_file_t *n, uint16_t off, uint16_t n_rows);

/* Bind n as the instance behind the ports/nvm.h globals. Pass NULL to
 * unbind (globals then fail closed). */
void nvm_file_activate(nvm_file_t *n);

#endif /* ARLO_SIM_NVM_FILE_H */
