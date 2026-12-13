/* Host test for boards/jzf/cornix/battery_curve.h.
 * cc -Wall -Wextra -Werror -I. -o /tmp/battery_curve_test tests/battery_curve_test.c
 */
#include <stdio.h>
#include <stdlib.h>

#include "boards/jzf/cornix/battery_curve.h"

static int failures;

static void expect(uint16_t mv, uint8_t want) {
    uint8_t got = cornix_lipo_mv_to_pct(mv);
    if (got != want) {
        fprintf(stderr, "FAIL: %u mV -> %u%%, want %u%%\n", mv, got, want);
        failures++;
    }
}

int main(void) {
    const size_t n = sizeof(cornix_lipo_curve) / sizeof(cornix_lipo_curve[0]);

    /* Table must be strictly descending, or the interpolation divides by zero
     * / goes backwards. */
    for (size_t i = 1; i < n; i++) {
        if (cornix_lipo_curve[i].mv >= cornix_lipo_curve[i - 1].mv ||
            cornix_lipo_curve[i].pct >= cornix_lipo_curve[i - 1].pct) {
            fprintf(stderr, "FAIL: curve not strictly descending at index %zu\n", i);
            failures++;
        }
    }

    /* Clamps. */
    expect(0, 0);
    expect(3000, 0);
    expect(3269, 0);
    expect(4200, 100);
    expect(4350, 100);
    expect(UINT16_MAX, 100);

    /* Every table point maps to itself. */
    for (size_t i = 0; i < n; i++) {
        expect(cornix_lipo_curve[i].mv, cornix_lipo_curve[i].pct);
    }

    /* Interpolation inside segments. */
    expect(3805, 41);  /* 3800..3820 -> 40..45 */
    expect(3440, 2);   /* 3270..3610 -> 0..5 */
    expect(4175, 97);  /* 4150..4200 -> 95..100 */

    /* Monotonic over the whole range. */
    uint8_t prev = 0;
    for (uint32_t mv = 3000; mv <= 4300; mv++) {
        uint8_t pct = cornix_lipo_mv_to_pct((uint16_t)mv);
        if (pct < prev) {
            fprintf(stderr, "FAIL: not monotonic at %u mV\n", (unsigned)mv);
            failures++;
            break;
        }
        prev = pct;
    }

    /* Filter: first sample seeds. */
    struct cornix_mv_filter f = {0};
    if (cornix_mv_filter_update(&f, 3820, false) != 3820) {
        fprintf(stderr, "FAIL: filter seed\n");
        failures++;
    }
    /* Single dip is attenuated to a quarter. */
    uint16_t got = cornix_mv_filter_update(&f, 3800, false);
    if (got != 3815) {
        fprintf(stderr, "FAIL: filter dip -> %u, want 3815\n", got);
        failures++;
    }
    /* Converges to a steady input. */
    for (int i = 0; i < 40; i++) {
        got = cornix_mv_filter_update(&f, 3750, false);
    }
    if (got != 3750) {
        fprintf(stderr, "FAIL: filter converge -> %u, want 3750\n", got);
        failures++;
    }
    /* VBUS present passes through; VBUS change re-seeds. */
    if (cornix_mv_filter_update(&f, 4000, true) != 4000 ||
        cornix_mv_filter_update(&f, 4050, true) != 4050) {
        fprintf(stderr, "FAIL: filter pass-through on VBUS\n");
        failures++;
    }
    if (cornix_mv_filter_update(&f, 3950, false) != 3950) {
        fprintf(stderr, "FAIL: filter re-seed on unplug\n");
        failures++;
    }
    /* Converges upward too (no monotonic clamp). */
    for (int i = 0; i < 40; i++) {
        got = cornix_mv_filter_update(&f, 3990, false);
    }
    if (got != 3990) {
        fprintf(stderr, "FAIL: filter rise -> %u, want 3990\n", got);
        failures++;
    }

    /* Charge detector: the plug-in voltage jump alone is not "full". */
    struct cornix_charge_detector d;
    const int64_t min = 60 * 1000;
    cornix_charge_start(&d, false);
    if (cornix_charge_update(&d, 4120, 0)) {
        fprintf(stderr, "FAIL: charge full on first high reading\n");
        failures++;
    }
    /* Constant-current climb (~1 mV/min, slowest case) never holds a 30 min plateau. */
    bool early = false;
    for (int t = 0; t <= 14; t++) {
        early |= cornix_charge_update(&d, (uint16_t)(4120 + 5 * t), t * 5 * min);
    }
    if (early) {
        fprintf(stderr, "FAIL: charge full while voltage still rising\n");
        failures++;
    }
    /* Constant-voltage plateau with +-4 mV noise: full after 30 min, not before. */
    int64_t cv_start = 75 * min;
    bool at29 = false, at31 = false;
    for (int t = 0; t <= 31; t++) {
        bool full = cornix_charge_update(&d, (uint16_t)(4205 + ((t % 3) - 1) * 4), cv_start + t * min);
        if (t == 29) at29 = full;
        if (t == 31) at31 = full;
    }
    if (at29 || !at31) {
        fprintf(stderr, "FAIL: charge plateau full at29=%d at31=%d, want 0/1\n", at29, at31);
        failures++;
    }
    /* Latched until restart (unplug); relaxation after termination stays full. */
    if (!cornix_charge_update(&d, 4150, cv_start + 40 * min)) {
        fprintf(stderr, "FAIL: charge full not latched\n");
        failures++;
    }
    /* Below the floor never counts as a plateau (e.g. weak charger, sagging cell). */
    cornix_charge_start(&d, false);
    bool low = false;
    for (int t = 0; t <= 120; t++) {
        low |= cornix_charge_update(&d, 4050, t * min);
    }
    if (low) {
        fprintf(stderr, "FAIL: charge full below floor\n");
        failures++;
    }
    /* Already full at rest when plugged in. */
    cornix_charge_start(&d, true);
    if (!cornix_charge_update(&d, 4180, 0)) {
        fprintf(stderr, "FAIL: charge already-full start\n");
        failures++;
    }

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    printf("battery curve tests passed\n");
    return EXIT_SUCCESS;
}
