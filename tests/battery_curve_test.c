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

    if (failures != 0) {
        return EXIT_FAILURE;
    }
    printf("battery curve tests passed\n");
    return EXIT_SUCCESS;
}
