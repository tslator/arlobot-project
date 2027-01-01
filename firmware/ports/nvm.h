/* ports/nvm.h — minimal NVRAM port interface (nvram-blob-v0 §9).
 *
 * Header-only port (repo-plan §3.1: ports/ holds headers, adapters hold the
 * implementations). All blob logic (header, CRC, state machines, commit
 * algorithm) lives in the pure-C core (nvmcore, D epic) on top of exactly
 * these three data operations plus the watchdog feed at the bottom of this
 * header; adapters provide them per target:
 *   - PSoC 5LP: emulated-EEPROM rows over the flash/SPC API
 *     (adapters/psoc5/adapters/nvm_eeprom.c, part of the Creator build;
 *     host-tested against mocked SPC APIs by test/test_nvm_eeprom.c)
 *   - Linux sim: 2048 B backing file (adapters/sim/nvm_file.c)
 *   - tests: the file backend behind an injected ops table (test_nvram.c
 *     rig) plus per-adapter host suites
 * Identical format, identical tests on both targets.
 *
 * Geometry (nvram §2, datasheet A1): total size 2048 B, organized as 128
 * rows of 16 B; the row is the write/erase granularity, and the erased
 * state is 0x00 (PSoC 5LP factory/erased state).
 *
 * Blocking semantics (nvram §9): every operation completes inline before
 * returning. nvm_write_rows performs a blocking erase+program of each
 * whole row — callers never need to erase before writing. Per-row cost
 * on PSoC 5LP is ~10 ms typical / 20 ms max, so long multi-row runs are
 * watchdog-relevant: a full 128-row erase takes roughly 0.6–2 s and the
 * caller must feed the watchdog around it. Adapters never feed the
 * watchdog internally (ADR-0031 addendum): a direct multi-row call is
 * unfed unless the caller feeds between rows — the core's one-row-per-
 * call loops (nvm_wdt_feed below) are the sanctioned pattern.
 *
 * Durability contract (nvram §9, amendment A3 / ADR-0035): a
 * write_rows/erase_rows that returns true is durable with respect to
 * storage-subsystem reset — subsequent nvm_read results reflect the
 * completed operation. An adapter may serve reads from a cache only if
 * the cache is coherent with the medium and the write was durable before
 * the call returned (write-through); write-back caching that defers
 * persistence past the return is nonconforming. Host-crash/power-loss
 * fidelity of the sim backing file is out of scope: nvram §12 T7 models
 * MCU power loss at the ops level, and pwrite already gives the sim its
 * page-cache visibility across processes and process restarts (no
 * fsync/O_DSYNC is required of the sim).
 */
#ifndef ARLO_PORTS_NVM_H
#define ARLO_PORTS_NVM_H

#include <stdbool.h>
#include <stdint.h>

#define NVM_SIZE 2048U    /* total backing-store size in bytes */
#define NVM_ROW_SIZE 16U  /* write/erase granularity in bytes */
#define NVM_NUM_ROWS 128U /* NVM_SIZE / NVM_ROW_SIZE */

/* Read len bytes at byte offset off (off + len <= NVM_SIZE). Returns false
 * on out-of-bounds requests, a NULL buf, or an underlying I/O failure. */
bool nvm_read(uint16_t off, uint8_t *buf, uint16_t len);

/* Write full rows starting at row-aligned byte offset off (off %
 * NVM_ROW_SIZE == 0, off + n_rows*NVM_ROW_SIZE <= NVM_SIZE). buf holds
 * n_rows*NVM_ROW_SIZE bytes. Each row write is a blocking erase+program
 * (~10 ms typ / 20 ms max per row), so callers need not erase first.
 * Returns false on out-of-bounds/unaligned requests, a NULL buf, or an
 * underlying I/O failure. A true return is durable per the header's
 * durability contract (nvram §9, A3). */
bool nvm_write_rows(uint16_t off, const uint8_t *buf, uint16_t n_rows);

/* Erase full rows starting at row-aligned byte offset off: fills each row
 * with 0x00 (the PSoC 5LP erased state), blocking ~10 ms typ / 20 ms max
 * per row (feed the watchdog around large erases). Same bounds rules as
 * nvm_write_rows. Returns false on out-of-bounds/unaligned requests or an
 * underlying I/O failure. A true return is durable per the header's
 * durability contract (nvram §9, A3). */
bool nvm_erase_rows(uint16_t off, uint16_t n_rows);

/* Reload the linked adapter's watchdog (the target's WDT feed: PSoC 5LP
 * the fault-seam WDT reload, sim wdt_feed). nvmcore's default-ops binding
 * calls this between rows of its commit and full-erase loops (ADR-0031),
 * so the production default composition (ops == NULL) bounds the
 * inter-feed gap to one row: never inside a row operation, never after a
 * failed row, never before the first row. Adapters must make it cheap and
 * idempotent (a WDT reload is a register write / timestamp update). */
void nvm_wdt_feed(void);

#endif /* ARLO_PORTS_NVM_H */
