#ifndef CORNIX_SPLIT_PARAMS_POLICY_H
#define CORNIX_SPLIT_PARAMS_POLICY_H

#include <stdbool.h>
#include <stdint.h>

struct cornix_split_params {
    uint16_t interval;
    uint16_t latency;
};

struct cornix_split_params_config {
    struct cornix_split_params active;
    struct cornix_split_params idle;
};

/*
 * cornix_left's typing-time split parameters. Must equal
 * CONFIG_ZMK_SPLIT_BLE_PREF_INT / _LATENCY in cornix_left_defconfig
 * (cornix_link_power.c asserts it).
 */
#define CORNIX_SPLIT_ACTIVE_INTERVAL 11U
#define CORNIX_SPLIT_ACTIVE_LATENCY 2U

#define CORNIX_SPLIT_RETRY_BASE_MS 250U
#define CORNIX_SPLIT_RETRY_MAX_ACTIVE_MS 1000U
#define CORNIX_SPLIT_RETRY_MAX_IDLE_MS 4000U

/*
 * Compute the next BLE connection-parameter step for the split link.
 *
 * Safety invariant: never change `interval` while `cur.latency > 0`.
 *
 * Issuing an interval change while the peripheral skips events (`latency > 0`)
 * triggers two failure modes in Zephyr 4.1's BLE controller:
 *   1. `instant` is placed only `latency + 6` events ahead, giving the right
 *      half ~2 listening slots before the anchor jump; back-to-back RF
 *      collisions miss both and drop the split link until supervision timeout.
 *   2. If the peripheral sleeps past `instant` (`instant_latency > 0`),
 *      `ull_conn_update_parameters()` (`ull_conn.c:2368`) subtracts from an
 *      already-zeroed `uint32_t window_widening_prepare_us`, underflowing and
 *      clamping RX window widening to `window_widening_max_us` (~22.35 ms).
 *
 * Step 1 (`cur.interval, latency = 0`) leaves the anchor grid untouched so it
 * cannot desync; once `cur.latency == 0` is confirmed, Step 2 shifts `interval`
 * while the peripheral listens on 6/6 events (`instant_latency == 0`).
 *
 * Returns true and writes `*out_next` when an update should be sent; returns
 * false when `cur` already matches the target parameters.
 */
static inline bool cornix_split_params_next(const struct cornix_split_params_config *cfg,
                                            struct cornix_split_params cur,
                                            bool want_idle,
                                            struct cornix_split_params *out_next) {
    struct cornix_split_params target = want_idle ? cfg->idle : cfg->active;

    if (cur.interval == target.interval && cur.latency == target.latency) {
        return false;
    }

    if (cur.interval != target.interval && cur.latency != 0) {
        out_next->interval = cur.interval;
        out_next->latency = 0;
        return true;
    }

    *out_next = target;
    return true;
}

/*
 * Peripheral side: is cornix_left in active use? The link runs exactly the
 * typing parameters then, and latency 0 once the left half goes idle. The
 * dongle holds 6 / 5 forever, so it must not match (the half would never sleep).
 */
static inline bool cornix_split_params_central_active(struct cornix_split_params cur) {
    return cur.interval == CORNIX_SPLIT_ACTIVE_INTERVAL &&
           cur.latency == CORNIX_SPLIT_ACTIVE_LATENCY;
}

/*
 * Capped exponential backoff for retrying rejected, busy, or timed-out LLCP
 * connection parameter updates. Never stops retrying while the link remains
 * mismatched so the split link can never stay stranded in Step 1 (latency 0)
 * or sluggish idle timing (43.75 ms) after waking to active typing.
 *
 * Active wake caps at 1 s to restore typing responsiveness quickly; idle
 * slowdown caps at 4 s to keep background retries gentle.
 */
static inline uint32_t cornix_split_params_retry_delay_ms(uint32_t attempt, bool want_idle) {
    uint32_t max_ms =
        want_idle ? CORNIX_SPLIT_RETRY_MAX_IDLE_MS : CORNIX_SPLIT_RETRY_MAX_ACTIVE_MS;
    uint32_t shift = (attempt < 6U) ? attempt : 6U;
    uint32_t delay = CORNIX_SPLIT_RETRY_BASE_MS << shift;
    return (delay > max_ms) ? max_ms : delay;
}

#endif
