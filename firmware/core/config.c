/* config.c — 19-key RAM config store core module (protocol §7,
 * safety-v0 §7 ROM bounds). See config.h for the full
 * contract: bounds come exclusively from the generated arlo_config_keys[]
 * table, validation is inclusive [min,max] with an atomic reject on any
 * violation, and telem.* violations report RATE_LIMIT per the §7 action
 * column.
 *
 * Pure C11: no libc beyond stddef (NULL), no libm (decision A6), no port
 * access — persistence (CFG_SAVE/CFG_LOAD) is adapter work on top
 * of this store.
 */
#include "config.h"

#include <stddef.h>

/* telem.* key family (0x05xx): the §7 action column prescribes
 * RATE_LIMIT instead of BAD_PAYLOAD for these keys' bound violations. */
#define ARLO_CFG_TELEM_KEY_MASK 0xFF00U
#define ARLO_CFG_TELEM_KEY_FAMILY 0x0500U

/* Whether key id belongs to the telem.* family (high byte 0x05). */
static int is_telem_key(uint16_t key) {
    return (key & ARLO_CFG_TELEM_KEY_MASK) == ARLO_CFG_TELEM_KEY_FAMILY;
}

void arlo_config_init(arlo_config_t *c) {
    size_t i;
    if (c == NULL) {
        return;
    }
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        c->values[i] = arlo_config_keys[i].default_value;
    }
}

void arlo_config_reset(arlo_config_t *c) {
    arlo_config_init(c);
}

int arlo_config_index(uint16_t key) {
    size_t i;
    for (i = 0; i < ARLO_CFG_KEY_COUNT; i++) {
        if (arlo_config_keys[i].key == key) {
            return (int)i;
        }
    }
    return -1;
}

arlo_cfg_result arlo_config_get(const arlo_config_t *c, uint16_t key, float *out) {
    int idx;
    if (c == NULL || out == NULL) {
        return ARLO_CFG_BAD_PAYLOAD;
    }
    idx = arlo_config_index(key);
    if (idx < 0) {
        return ARLO_CFG_BAD_PAYLOAD;
    }
    *out = c->values[idx];
    return ARLO_CFG_OK;
}

arlo_cfg_result arlo_config_set(arlo_config_t *c, uint16_t key, float value) {
    int idx;
    const arlo_config_key_t *k;
    if (c == NULL) {
        return ARLO_CFG_BAD_PAYLOAD;
    }
    idx = arlo_config_index(key);
    if (idx < 0) {
        return ARLO_CFG_BAD_PAYLOAD;
    }
    k = &arlo_config_keys[idx];
    /* Inclusive bounds. NaN fails this test (both comparisons false) and
     * is rejected like any other out-of-range value. The live value is
     * written only after every check passes — atomic reject otherwise. */
    if (!(value >= k->min_value && value <= k->max_value)) {
        return is_telem_key(key) ? ARLO_CFG_RATE_LIMIT : ARLO_CFG_BAD_PAYLOAD;
    }
    c->values[idx] = value;
    return ARLO_CFG_OK;
}
