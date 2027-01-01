/*
 * ATORCH T3 Open Firmware — Two-Key Input for Meters Without Touch
 * SPDX-License-Identifier: AGPL-3.0-or-later
 * Copyright (c) 2026 - André M Maree / KSS Technologies (Pty) Ltd.
 *
 * Turns the raw key mask of t3_bsp_scan_keys() into clicks and holds. A click counts on release, a hold
 * as soon as it is long enough. Pure C99, owned by the UI task.
 */
#ifndef T3_KEYS_H
#define T3_KEYS_H

#include <stdint.h>

#define T3_KEY_FN             1U    /* PB07: Function */
#define T3_KEY_BR             2U    /* PA11: Brightness */
#define T3_KEYS_HOLD_MS       600U
#define T3_KEYS_RELEASE_MS    40U   /* shorter gaps are contact bounce */
#define T3_KEYS_CHORD_MS      3000U /* both keys: restart into the bootloader */

typedef enum {
    T3_KEV_NONE = 0,
    T3_KEV_PRESS,      /* a key went down */
    T3_KEV_CLICK,
    T3_KEV_HOLD,
    T3_KEV_CHORD
} t3_kev_t;

typedef struct {
    uint32_t down_ms;
    uint32_t open_ms;
    uint32_t chord_ms;
    uint8_t  key;      /* pressed key, 0 = none; still set while its click or hold is reported */
    uint8_t  open;     /* contact reads open since open_ms */
    uint8_t  fired;    /* the hold was reported */
    uint8_t  chord;    /* 1 = both keys down, 2 = already reported */
    uint8_t  ignore;   /* until every key is released */
} t3_keys_t;

/* Ignore the key that is down now, until it is released. Both keys still work. */
static inline void t3_keys_ignore(t3_keys_t *k)
{
    k->ignore = 1U;
    k->open   = 0U;
}

/* How long the current key is down, 0 if none counts. Contact bounce does not interrupt it. */
static inline uint32_t t3_keys_held_ms(const t3_keys_t *k, uint32_t now_ms)
{
    return (k->key && !k->ignore && k->fired != 2U) ? (uint32_t)(now_ms - k->down_ms) : 0U;
}

/* Call on every input poll. k->key tells which key a PRESS, CLICK or HOLD belongs to. */
static inline t3_kev_t t3_keys_step(t3_keys_t *k, uint32_t mask, uint32_t now_ms)
{
    mask &= (T3_KEY_FN | T3_KEY_BR);
    if (mask == (T3_KEY_FN | T3_KEY_BR)) {
        t3_keys_ignore(k);
        if (!k->chord) {
            k->chord    = 1U;
            k->chord_ms = now_ms;
        } else if (k->chord == 1U && (uint32_t)(now_ms - k->chord_ms) >= T3_KEYS_CHORD_MS) {
            k->chord = 2U;
            return T3_KEV_CHORD;
        }
        return T3_KEV_NONE;
    }
    k->chord = 0U;

    if (mask == 0U) {
        if (k->fired == 2U) k->key = k->fired = 0U; /* the click was reported */
        if (!k->key && !k->ignore) return T3_KEV_NONE;
        if (!k->open) {
            k->open    = 1U;
            k->open_ms = now_ms;
            return T3_KEV_NONE;
        }
        if ((uint32_t)(now_ms - k->open_ms) < T3_KEYS_RELEASE_MS) return T3_KEV_NONE;
        uint8_t click = (k->key && !k->ignore && !k->fired) ? 1U : 0U;
        k->open = k->ignore = k->fired = 0U;
        if (click) {
            k->fired = 2U; /* k->key stays readable until the next step */
            return T3_KEV_CLICK;
        }
        k->key = 0U;
        return T3_KEV_NONE;
    }

    k->open = 0U;
    if (k->ignore) return T3_KEV_NONE;
    if (k->fired == 2U) k->key = k->fired = 0U;
    if (!k->key) {
        k->key     = (uint8_t)mask;
        k->down_ms = now_ms;
        return T3_KEV_PRESS;
    }
    if (k->key != mask) { /* slid from one key to the other */
        t3_keys_ignore(k);
        return T3_KEV_NONE;
    }
    if (!k->fired && (uint32_t)(now_ms - k->down_ms) >= T3_KEYS_HOLD_MS) {
        k->fired = 1U;
        return T3_KEV_HOLD;
    }
    return T3_KEV_NONE;
}

#endif /* T3_KEYS_H */
