#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "boards/shields/cornix_indicator/tx_power_policy.h"

#define SAMPLE(...) (&(struct cornix_tx_power_sample){__VA_ARGS__})

static void test_startup_no_packet_and_invalid_rssi_stay_at_plus_eight(void) {
    struct cornix_tx_power_state st;
    int8_t out = 0;

    cornix_tx_power_reset(&st);
    assert(st.current_dbm == 8);

    /* Fresh link at +8 dBm before first packet: no-op, no redundant HCI write. */
    assert(!cornix_tx_power_update(&st, SAMPLE(.rssi = -127, .has_fresh_rssi = false), &out));
    assert(st.current_dbm == 8);

    /* Two valid 5 s strong samples, interrupted by bogus readings. */
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = 127, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(st.strong_streak == 0);
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = 0, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -5, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(st.current_dbm == 8);
}

static void test_fast_guard_polls_do_not_prematurely_step_down(void) {
    struct cornix_tx_power_state st;
    int8_t out = 0;

    cornix_tx_power_reset(&st);

    /* 20 fast-guard (200 ms) samples without allow_step_down must not drop TX power. */
    for (int i = 0; i < 20; i++) {
        assert(!cornix_tx_power_update(
            &st, SAMPLE(.rssi = -44, .has_fresh_rssi = true, .allow_step_down = false), &out));
    }
    assert(st.current_dbm == 8 && st.strong_streak == 0);

    /* Three 5 s step-down epochs drop +8 -> 0 dBm when a 200 ms dip (-55 dBm)
     * occurred mid-window, respecting the worst RSSI seen across fast checks.
     */
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -55, .has_fresh_rssi = true, .allow_step_down = false), &out));
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(out == 0 && st.current_dbm == 0);

    /* Three clean -45 dBm 5 s epochs now step 0 -> -4 dBm. */
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(!cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out));
    assert(out == -4 && st.current_dbm == -4);
}

static void test_packet_blackout_or_stall_ignores_stale_rssi_and_boosts_immediately(void) {
    struct cornix_tx_power_state st;
    int8_t out = 0;

    cornix_tx_power_reset(&st);
    for (int i = 0; i < 3; i++) {
        cornix_tx_power_update(
            &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out);
    }
    assert(st.current_dbm == -4);

    /* Case A: total signal blackout — zero new packets arrived in the 200 ms
     * fast-guard window (`has_fresh_rssi == false`), even if the last historical
     * RSSI was -45 dBm. Must blast straight back to +8 dBm on that single tick.
     */
    assert(cornix_tx_power_update(
        &st, SAMPLE(.rssi = -45, .has_fresh_rssi = false, .allow_step_down = false), &out));
    assert(out == 8 && st.current_dbm == 8);

    /* Drop back to -4 dBm, then test Case B: 1 strong packet arrived early in
     * the 200 ms window (-45 dBm), followed by missed mandatory sync events
     * (`link_stalled == true`). Must still blast straight back to +8 dBm.
     */
    for (int i = 0; i < 3; i++) {
        cornix_tx_power_update(
            &st, SAMPLE(.rssi = -45, .has_fresh_rssi = true, .allow_step_down = true), &out);
    }
    assert(st.current_dbm == -4);
    assert(cornix_tx_power_update(&st,
                                  SAMPLE(.rssi = -45,
                                         .has_fresh_rssi = true,
                                         .link_stalled = true,
                                         .allow_step_down = false),
                                  &out));
    assert(out == 8 && st.current_dbm == 8);
}

static void test_hysteresis_deadband_and_fast_step_up(void) {
    struct cornix_tx_power_state st;
    int8_t out = 0;

    cornix_tx_power_reset(&st);
    for (int i = 0; i < 3; i++) {
        cornix_tx_power_update(
            &st, SAMPLE(.rssi = -46, .has_fresh_rssi = true, .allow_step_down = true), &out);
    }
    assert(st.current_dbm == -4);

    /* Drift into [-56, -50) deadband: holds -4 dBm without chattering. */
    for (int i = 0; i < 10; i++) {
        assert(!cornix_tx_power_update(
            &st, SAMPLE(.rssi = -56, .has_fresh_rssi = true, .allow_step_down = true), &out));
        assert(!cornix_tx_power_update(
            &st, SAMPLE(.rssi = -51, .has_fresh_rssi = true, .allow_step_down = false), &out));
    }
    assert(st.current_dbm == -4);

    /* Fast-guard (200 ms) sees -58 dBm (< -56, >= -66): immediate step to 0 dBm. */
    assert(cornix_tx_power_update(
        &st, SAMPLE(.rssi = -58, .has_fresh_rssi = true, .allow_step_down = false), &out));
    assert(out == 0 && st.current_dbm == 0);

    /* Ultra-weak -110 dBm packet (< -74) immediately jumps straight to +8 dBm. */
    assert(cornix_tx_power_update(
        &st, SAMPLE(.rssi = -110, .has_fresh_rssi = true, .allow_step_down = false), &out));
    assert(out == 8 && st.current_dbm == 8);
}

int main(void) {
    test_startup_no_packet_and_invalid_rssi_stay_at_plus_eight();
    test_fast_guard_polls_do_not_prematurely_step_down();
    test_packet_blackout_or_stall_ignores_stale_rssi_and_boosts_immediately();
    test_hysteresis_deadband_and_fast_step_up();
    puts("tx power policy tests passed");
    return 0;
}
