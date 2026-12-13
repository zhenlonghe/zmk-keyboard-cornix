/*
 * Pure-C eager-press + deferred-release + post-release refractory debouncer.
 *
 * Kept free of Zephyr headers so it compiles standalone in host unit tests
 * (tests/cornix_debounce_test.c).
 *
 * Why stock ZMK `debounce-press-ms = <0>` chatters on release rebound:
 *   Stock ZMK's integrator debouncer resets its counter to 0 the instant a key
 *   latches released. With `press_ms == 0`, a single-microsecond spring rebound
 *   touch 1 ms after release immediately latches a phantom second press
 *   (observed on home-row key A when lowering symmetric debounce to 3 ms).
 *
 * Adding a post-release refractory window (`cooldown_ms`, e.g. 6 ms after an
 * 8 ms open release window = 14 ms total post-lift chatter immunity) swallows
 * late leaf rebound completely while keeping the initial keydown at 0.0 ms.
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef CORNIX_DEBOUNCE_H
#define CORNIX_DEBOUNCE_H

#include <stdbool.h>
#include <stdint.h>

#define CORNIX_DEBOUNCE_COUNTER_MAX 16383U

struct cornix_debounce_config {
    uint16_t press_ms;
    uint16_t release_ms;
    uint16_t cooldown_ms;
};

struct cornix_debounce_state {
    bool pressed;
    bool changed;
    uint16_t counter;
    uint16_t cooldown_rem_ms;
};

static inline uint16_t cornix_debounce_add_clamped(uint16_t val, uint16_t delta) {
    uint32_t sum = (uint32_t)val + delta;
    return (sum > CORNIX_DEBOUNCE_COUNTER_MAX) ? CORNIX_DEBOUNCE_COUNTER_MAX : (uint16_t)sum;
}

static inline uint16_t cornix_debounce_sub_clamped(uint16_t val, uint16_t delta) {
    return (val > delta) ? (uint16_t)(val - delta) : 0U;
}

static inline void cornix_debounce_update(struct cornix_debounce_state *st,
                                          bool active,
                                          uint16_t elapsed_ms,
                                          const struct cornix_debounce_config *cfg) {
    st->changed = false;

    if (!st->pressed) {
        if (st->cooldown_rem_ms > 0U) {
            if (st->cooldown_rem_ms > elapsed_ms) {
                st->cooldown_rem_ms = (uint16_t)(st->cooldown_rem_ms - elapsed_ms);
                st->counter = 0U;
                return;
            }
            /* Cooldown just finished on this tick: evaluate current `active`
             * cleanly with a zeroed integrator so sustained re-presses held
             * past the cooldown window still register.
             */
            st->cooldown_rem_ms = 0U;
            st->counter = 0U;
        }

        if (!active) {
            st->counter = cornix_debounce_sub_clamped(st->counter, elapsed_ms);
            return;
        }

        if (st->counter < cfg->press_ms) {
            st->counter = cornix_debounce_add_clamped(st->counter, elapsed_ms);
            return;
        }

        st->pressed = true;
        st->counter = 0U;
        st->changed = true;
        return;
    }

    /* Currently latched pressed. */
    if (active) {
        st->counter = cornix_debounce_sub_clamped(st->counter, elapsed_ms);
        return;
    }

    if (st->counter < cfg->release_ms) {
        st->counter = cornix_debounce_add_clamped(st->counter, elapsed_ms);
        return;
    }

    st->pressed = false;
    st->counter = 0U;
    st->cooldown_rem_ms = cfg->cooldown_ms;
    st->changed = true;
}

/* Must remain true until `cooldown_rem_ms` drains to 0 so the matrix driver
 * never re-enters GPIO interrupt sleep with leftover cooldown on a key.
 */
static inline bool cornix_debounce_is_active(const struct cornix_debounce_state *st) {
    return st->pressed || st->counter > 0U || st->cooldown_rem_ms > 0U;
}

static inline bool cornix_debounce_is_pressed(const struct cornix_debounce_state *st) {
    return st->pressed;
}

static inline bool cornix_debounce_get_changed(const struct cornix_debounce_state *st) {
    return st->changed;
}

#endif
