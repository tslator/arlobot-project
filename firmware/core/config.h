/* config.h — 19-key RAM config store core module (protocol §7,
 * safety-v0 §7 ROM bounds, safety-v0 sim case S14).
 *
 * Pure-C11 RAM store: no port access, no libc beyond stdint/stddef, no
 * persistence (CFG_SAVE/CFG_LOAD to NVRAM and the dispatcher that decodes
 * CFG_SET payloads and maps results to ACK/NACK live outside this module).
 *
 * Single source of truth for keys and bounds: the generated table
 * arlo_config_keys[] (gen/arlobot_codec.c) already carries key id, frozen
 * default and safety-v0 §7 min/max per key — this module indexes that
 * table and never duplicates a bound. values[i] is the live value of
 * arlo_config_keys[i]; a linear lookup over the 19 entries is fine at
 * CFG_SET rates.
 *
 * Apply-time validation (§7 "CFG_SET applies live", safety-v0 §7 action
 * column), atomic reject on any violation — the live value is untouched:
 *  - unknown key            -> ARLO_CFG_BAD_PAYLOAD
 *  - value outside [min,max] (inclusive bounds)
 *      - telem.* keys       -> ARLO_CFG_RATE_LIMIT (the §7 action for
 *                              telem.* is "RATE_LIMIT on violation";
 *                              0 = off is inside the bounds)
 *      - all other keys     -> ARLO_CFG_BAD_PAYLOAD
 *  - NaN fails the range test and is rejected like any out-of-range value
 *
 * The result enum is deliberately small so the dispatcher maps it
 * straight onto the §4 NACK error codes (BAD_PAYLOAD = 2, RATE_LIMIT = 8)
 * or ACK on success.
 */
/* design: arlobot-protocol-v0 §7 */
/* design: safety-v0 §7 */
#ifndef ARLOBOT_CONFIG_H
#define ARLOBOT_CONFIG_H

#include <stdint.h>

#include "arlobot_codec.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Result of a config get/set (see module header for the mapping rules).
 * OK -> ACK; BAD_PAYLOAD -> NACK(ARLO_NACK_BAD_PAYLOAD);
 * RATE_LIMIT -> NACK(ARLO_NACK_RATE_LIMIT). */
typedef enum {
    ARLO_CFG_OK = 0,
    ARLO_CFG_BAD_PAYLOAD = 1,
    ARLO_CFG_RATE_LIMIT = 2
} arlo_cfg_result;

/* RAM store: one f32 per §7 key, in generated-table order. Exposed so
 * callers can embed or statically allocate it; arlo_config_init fills it
 * with the ROM defaults. */
typedef struct arlo_config {
    float values[ARLO_CFG_KEY_COUNT];
} arlo_config_t;

/* Load the frozen §7 defaults from the generated table into every slot
 * (power-on init). NULL c is a no-op. */
void arlo_config_init(arlo_config_t *c);

/* Reset-to-defaults (CFG_CLEAR semantics, §7): every slot returns to its
 * ROM default exactly as at init. NULL c is a no-op. */
void arlo_config_reset(arlo_config_t *c);

/* Table index for a key id: an index in [0, ARLO_CFG_KEY_COUNT) if the
 * key exists, -1 if unknown. */
int arlo_config_index(uint16_t key);

/* Read the live value for key. Unknown key, NULL c or NULL out return
 * ARLO_CFG_BAD_PAYLOAD and leave *out untouched. */
arlo_cfg_result arlo_config_get(const arlo_config_t *c, uint16_t key, float *out);

/* Apply a new value (CFG_SET semantics): accepted only inside the key's
 * inclusive [min,max] ROM bounds; any rejection (unknown key, out of
 * range, NaN, NULL c) leaves the live value untouched (atomic reject).
 * telem.* violations report ARLO_CFG_RATE_LIMIT, all others
 * ARLO_CFG_BAD_PAYLOAD. */
arlo_cfg_result arlo_config_set(arlo_config_t *c, uint16_t key, float value);

#ifdef __cplusplus
}
#endif

#endif /* ARLOBOT_CONFIG_H */
