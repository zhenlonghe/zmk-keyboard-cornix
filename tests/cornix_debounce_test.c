#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "boards/jzf/cornix/cornix_debounce.h"

static const struct cornix_debounce_config EAGER_CFG = {
    .press_ms = 0,
    .release_ms = 8,
    .cooldown_ms = 6,
};

static void test_zero_latency_press_and_press_bounce_immunity(void) {
    struct cornix_debounce_state st = {0};

    /* First active scan latches pressed at 0.0 ms. */
    cornix_debounce_update(&st, true, 1, &EAGER_CFG);
    assert(cornix_debounce_get_changed(&st));
    assert(cornix_debounce_is_pressed(&st));
    assert(cornix_debounce_is_active(&st));

    /* Severe press contact bounce (open/closed chatter for 6 ms) must never drop press. */
    const bool chatter[] = {false, false, true, false, false, false, true, true};
    for (size_t i = 0; i < sizeof(chatter) / sizeof(chatter[0]); i++) {
        cornix_debounce_update(&st, chatter[i], 1, &EAGER_CFG);
        assert(!cornix_debounce_get_changed(&st));
        assert(cornix_debounce_is_pressed(&st));
    }
}

static void test_deferred_release_and_post_release_refractory_swallows_rebound(void) {
    struct cornix_debounce_state st = {0};

    cornix_debounce_update(&st, true, 1, &EAGER_CFG);
    assert(cornix_debounce_is_pressed(&st));

    /* 8 scans open builds counter 0->8; 9th open scan latches release. */
    for (int i = 0; i < 8; i++) {
        cornix_debounce_update(&st, false, 1, &EAGER_CFG);
        assert(!cornix_debounce_get_changed(&st));
        assert(cornix_debounce_is_pressed(&st));
    }
    cornix_debounce_update(&st, false, 1, &EAGER_CFG);
    assert(cornix_debounce_get_changed(&st));
    assert(!cornix_debounce_is_pressed(&st));
    assert(st.cooldown_rem_ms == 6);

    /* Leaf spring rebounds closed during the 6 ms refractory window (ticks 1..5):
     * must produce zero phantom double-presses, and is_active must remain true
     * until cooldown drains completely to 0.
     */
    const bool rebound[] = {true, false, true, true, false};
    for (int i = 0; i < 5; i++) {
        cornix_debounce_update(&st, rebound[i], 1, &EAGER_CFG);
        assert(!cornix_debounce_get_changed(&st));
        assert(!cornix_debounce_is_pressed(&st));
        assert(cornix_debounce_is_active(&st));
    }

    /* Tick 6 with switch open finishes cooldown -> matrix can return to IRQ sleep. */
    cornix_debounce_update(&st, false, 1, &EAGER_CFG);
    assert(!cornix_debounce_get_changed(&st));
    assert(!cornix_debounce_is_pressed(&st));
    assert(!cornix_debounce_is_active(&st));
    assert(st.cooldown_rem_ms == 0);

    /* Next press hours later fires immediately on scan 0 again. */
    cornix_debounce_update(&st, true, 1, &EAGER_CFG);
    assert(cornix_debounce_get_changed(&st));
    assert(cornix_debounce_is_pressed(&st));
}

static void test_sustained_repress_held_past_cooldown_still_registers(void) {
    struct cornix_debounce_state st = {0};

    cornix_debounce_update(&st, true, 1, &EAGER_CFG);
    for (int i = 0; i < 9; i++) {
        cornix_debounce_update(&st, false, 1, &EAGER_CFG);
    }
    assert(!cornix_debounce_is_pressed(&st) && st.cooldown_rem_ms == 6);

    /* Key pressed early during cooldown and kept held through tick 6:
     * suppressed during ticks 1..5, then registers cleanly on tick 6.
     */
    for (int i = 0; i < 5; i++) {
        cornix_debounce_update(&st, true, 1, &EAGER_CFG);
        assert(!cornix_debounce_is_pressed(&st));
    }
    cornix_debounce_update(&st, true, 1, &EAGER_CFG);
    assert(cornix_debounce_get_changed(&st));
    assert(cornix_debounce_is_pressed(&st));
}

static void test_nonzero_press_ms_mode(void) {
    const struct cornix_debounce_config deferred_cfg = {
        .press_ms = 2,
        .release_ms = 5,
        .cooldown_ms = 4,
    };
    struct cornix_debounce_state st = {0};

    cornix_debounce_update(&st, true, 1, &deferred_cfg);
    assert(!cornix_debounce_is_pressed(&st));
    cornix_debounce_update(&st, true, 1, &deferred_cfg);
    assert(!cornix_debounce_is_pressed(&st));
    cornix_debounce_update(&st, true, 1, &deferred_cfg);
    assert(cornix_debounce_get_changed(&st) && cornix_debounce_is_pressed(&st));
}

int main(void) {
    test_zero_latency_press_and_press_bounce_immunity();
    test_deferred_release_and_post_release_refractory_swallows_rebound();
    test_sustained_repress_held_past_cooldown_still_registers();
    test_nonzero_press_ms_mode();
    puts("cornix debounce tests passed");
    return 0;
}
