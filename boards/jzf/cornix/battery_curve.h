/*
 * LiPo open-circuit voltage -> state-of-charge curve for battery_cornix.c.
 * Header-only and free of Zephyr dependencies so tests/battery_curve_test.c
 * can compile it on the host (same pattern as reconnect_policy.h).
 *
 * SPDX-License-Identifier: MIT
 */

#pragma once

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
