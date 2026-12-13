/*
 * LiPo open-circuit voltage -> state-of-charge curve for battery_cornix.c.
 * Header-only and free of Zephyr dependencies so tests/battery_curve_test.c
 * can compile it on the host (same pattern as reconnect_policy.h).
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct cornix_soc_point {
    uint16_t mv;
    uint8_t pct;
};

/* Typical single-cell LiPo open-circuit discharge curve, strictly descending
 * in both columns. Linear interpolation between points; clamped to 100% above
 * the first point and 0% below the last. */
static const struct cornix_soc_point cornix_lipo_curve[] = {
    {4200, 100}, {4150, 95}, {4110, 90}, {4080, 85}, {4020, 80}, {3980, 75}, {3950, 70},
    {3910, 65},  {3870, 60}, {3850, 55}, {3840, 50}, {3820, 45}, {3800, 40}, {3790, 35},
    {3770, 30},  {3750, 25}, {3730, 20}, {3710, 15}, {3690, 10}, {3610, 5},  {3270, 0},
};

static inline uint8_t cornix_lipo_mv_to_pct(uint16_t mv) {
    const size_t n = sizeof(cornix_lipo_curve) / sizeof(cornix_lipo_curve[0]);

    if (mv >= cornix_lipo_curve[0].mv) {
        return 100;
    }
    for (size_t i = 1; i < n; i++) {
        const struct cornix_soc_point hi = cornix_lipo_curve[i - 1];
        const struct cornix_soc_point lo = cornix_lipo_curve[i];

        if (mv >= lo.mv) {
            return (uint8_t)(lo.pct + (uint32_t)(mv - lo.mv) * (uint32_t)(hi.pct - lo.pct) /
                                          (uint32_t)(hi.mv - lo.mv));
        }
    }
    return 0;
}

/* Exponential moving average of the divider reading, for the plateau where
 * the curve runs ~0.3%/mV: SAADC noise plus a sample landing on a radio or
 * LED-rail load dip is a few mV, enough to make the reported level wobble a
 * point or two between ZMK's 300 s samples. alpha = 1/4 (time constant ~4
 * samples, ~20 min) is far faster than a keyboard's days-long discharge.
 *
 * No monotonic clamp: a single sample caught under LED load would latch the
 * level low until the next charge and could trip the 20% alert early.
 *
 * While VBUS is present the raw reading passes straight through (the cell
 * voltage rises steadily under charge), and any VBUS change re-seeds the
 * filter so plug-in / unplug steps show at once instead of being smeared. */
struct cornix_mv_filter {
    int32_t q4; /* filtered millivolts << 4 */
    bool primed;
    bool vbus;
};

static inline uint16_t cornix_mv_filter_update(struct cornix_mv_filter *f, uint16_t mv, bool vbus) {
    if (!f->primed || vbus || vbus != f->vbus) {
        f->q4 = (int32_t)mv << 4;
        f->primed = true;
        f->vbus = vbus;
        return mv;
    }
    f->q4 += (((int32_t)mv << 4) - f->q4) / 4;
    return (uint16_t)((f->q4 + 8) >> 4);
}

/* Charge-complete detection for the indicator. The board has no charger
 * status pin, so "full" has to come from the divider voltage, but not from
 * cornix_lipo_mv_to_pct(): charge current lifts the terminal voltage, and a
 * 74% cell read 4159 mV (95%, "full") moments after plug-in, so the charging
 * LED went dark before the cell was charged. Instead, wait for the charger's
 * constant-voltage phase, where the cell pins near 4.2 V and stops rising:
 * full = at least CORNIX_CHARGE_FULL_MIN_MV with no rise above
 * CORNIX_CHARGE_PLATEAU_MV for CORNIX_CHARGE_PLATEAU_MS. In the
 * constant-current phase the voltage climbs several mV per minute, so a 30 min
 * plateau only appears once current is tapering. The floor sits well under
 * 4.2 V to tolerate divider/SAADC offset. A half already >= 95% at rest when
 * plugged in starts out full (the charger may not even restart). Once full,
 * it stays full until unplugged. */
#define CORNIX_CHARGE_FULL_MIN_MV 4100U
#define CORNIX_CHARGE_PLATEAU_MV 10U
#define CORNIX_CHARGE_PLATEAU_MS (30 * 60 * 1000)

struct cornix_charge_detector {
    bool full;
    bool tracking;
    uint16_t ref_mv;
    int64_t ref_since_ms;
};

static inline void cornix_charge_start(struct cornix_charge_detector *d, bool already_full) {
    d->full = already_full;
    d->tracking = false;
    d->ref_mv = 0;
    d->ref_since_ms = 0;
}

/* Feed every voltage reading taken while VBUS is present; returns d->full. */
static inline bool cornix_charge_update(struct cornix_charge_detector *d, uint16_t mv,
                                        int64_t now_ms) {
    if (d->full) {
        return true;
    }
    if (mv < CORNIX_CHARGE_FULL_MIN_MV) {
        d->tracking = false;
        return false;
    }
    if (!d->tracking || mv > d->ref_mv + CORNIX_CHARGE_PLATEAU_MV) {
        d->tracking = true;
        d->ref_mv = mv;
        d->ref_since_ms = now_ms;
        return false;
    }
    if (now_ms - d->ref_since_ms >= CORNIX_CHARGE_PLATEAU_MS) {
        d->full = true;
    }
    return d->full;
}
