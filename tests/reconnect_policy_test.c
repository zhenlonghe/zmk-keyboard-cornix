#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "boards/shields/cornix_indicator/reconnect_policy.h"

#define INPUTS(...) (&(struct cornix_reconnect_inputs){__VA_ARGS__})

static void test_startup_does_not_schedule(void) {
    struct cornix_reconnect_policy policy = {0};
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true)) ==
           CORNIX_RECONNECT_NONE);
    assert(!policy.armed);
}

static void test_single_link_loss_uses_native_reconnect(void) {
    struct cornix_reconnect_policy policy = {0};
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true,
                                                          .peer_connected = true,
                                                          .recent_activity = true)) ==
           CORNIX_RECONNECT_NONE);
    assert(policy.armed);
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true,
                                                          .recent_activity = true)) ==
           CORNIX_RECONNECT_NONE);
    assert(!policy.pending);
}

static void test_dual_loss_schedules_recovery(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true)) ==
           CORNIX_RECONNECT_SCHEDULE);
    assert(policy.pending);
}

static void test_idle_dual_loss_waits_for_activity(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true));
    assert(policy.armed);
    assert(cornix_reconnect_policy_update(&policy, INPUTS()) == CORNIX_RECONNECT_NONE);
    assert(!policy.pending);
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true)) ==
           CORNIX_RECONNECT_SCHEDULE);
}

static void test_reconnect_cancels_recovery(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true));
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true,
                                                          .recent_activity = true)) ==
           CORNIX_RECONNECT_CANCEL);
    assert(!policy.pending);
}

static void test_expiry_recovers_only_once(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true));
    assert(cornix_reconnect_policy_expired(&policy, INPUTS(.recent_activity = true)));
    assert(!policy.armed);
    assert(!policy.pending);
    assert(!cornix_reconnect_policy_expired(&policy, INPUTS(.recent_activity = true)));
}

static void test_stale_activity_keeps_pending_recovery(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true));
    assert(cornix_reconnect_policy_update(&policy, INPUTS()) == CORNIX_RECONNECT_NONE);
    assert(policy.pending);
}

static void test_expiry_ignores_stale_activity(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true));
    assert(cornix_reconnect_policy_expired(&policy, INPUTS()));
}

static void test_sleep_cancels_recovery(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true));
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.deep_sleeping = true,
                                                          .recent_activity = true)) ==
           CORNIX_RECONNECT_CANCEL);
    assert(!cornix_reconnect_policy_expired(&policy, INPUTS(.deep_sleeping = true,
                                                            .recent_activity = true)));
}

static void test_usb_active_does_not_schedule(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    assert(cornix_reconnect_policy_update(&policy, INPUTS(.usb_active = true,
                                                          .recent_activity = true)) ==
           CORNIX_RECONNECT_NONE);
    assert(!policy.pending);
    assert(policy.armed);
}

static void test_usb_active_blocks_expiry(void) {
    struct cornix_reconnect_policy policy = {0};
    cornix_reconnect_policy_update(&policy, INPUTS(.host_connected = true, .peer_connected = true,
                                                   .recent_activity = true));
    cornix_reconnect_policy_update(&policy, INPUTS(.recent_activity = true));
    assert(policy.pending);
    assert(!cornix_reconnect_policy_expired(&policy, INPUTS(.usb_active = true,
                                                            .recent_activity = true)));
    assert(!policy.pending);
}

static void test_soft_heal_single_link_kicks_only_broken_side_and_caps_at_three(void) {
    struct cornix_soft_heal_policy heal = {0};
    uint8_t host_attempt = 0;

    /* Host stays connected; only split peer drops while user is typing. */
    const struct cornix_reconnect_inputs *peer_down =
        INPUTS(.host_connected = true, .peer_connected = false, .recent_activity = true);

    assert(cornix_soft_heal_delay_ms(&heal, peer_down) == 5000);
    assert(cornix_soft_heal_update(&heal, peer_down) == CORNIX_RECONNECT_SCHEDULE);
    assert(cornix_soft_heal_expired(&heal, peer_down, &host_attempt) ==
           CORNIX_SOFT_HEAL_TARGET_PEER);
    assert(host_attempt == 0);

    /* Attempts 2 and 3 use 10 s spacing, then stop quietly. */
    assert(cornix_soft_heal_delay_ms(&heal, peer_down) == 10000);
    assert(cornix_soft_heal_update(&heal, peer_down) == CORNIX_RECONNECT_SCHEDULE);
    assert(cornix_soft_heal_expired(&heal, peer_down, &host_attempt) ==
           CORNIX_SOFT_HEAL_TARGET_PEER);

    assert(cornix_soft_heal_update(&heal, peer_down) == CORNIX_RECONNECT_SCHEDULE);
    assert(cornix_soft_heal_expired(&heal, peer_down, &host_attempt) ==
           CORNIX_SOFT_HEAL_TARGET_PEER);

    /* Capped after 3 kicks while continuously active. */
    assert(cornix_soft_heal_update(&heal, peer_down) == CORNIX_RECONNECT_NONE);

    /* Going idle and coming back grants one fresh lossless kick. */
    assert(cornix_soft_heal_update(&heal, INPUTS(.host_connected = true)) ==
           CORNIX_RECONNECT_NONE);
    assert(cornix_soft_heal_update(&heal, peer_down) == CORNIX_RECONNECT_SCHEDULE);
    assert(cornix_soft_heal_expired(&heal, peer_down, &host_attempt) ==
           CORNIX_SOFT_HEAL_TARGET_PEER);
}

static void test_soft_heal_usb_suppresses_host_kick_but_heals_peer(void) {
    struct cornix_soft_heal_policy heal = {0};
    uint8_t host_attempt = 99;

    const struct cornix_reconnect_inputs *usb_no_peer =
        INPUTS(.usb_active = true, .peer_connected = false, .recent_activity = true);

    assert(cornix_soft_heal_update(&heal, usb_no_peer) == CORNIX_RECONNECT_SCHEDULE);
    assert(cornix_soft_heal_expired(&heal, usb_no_peer, &host_attempt) ==
           CORNIX_SOFT_HEAL_TARGET_PEER);
    assert(host_attempt == 0);
}

static void test_soft_heal_host_escalates_attempts_and_cancels_on_reconnect(void) {
    struct cornix_soft_heal_policy heal = {0};
    uint8_t host_attempt = 0;

    const struct cornix_reconnect_inputs *host_down =
        INPUTS(.host_connected = false, .peer_connected = true, .recent_activity = true);

    assert(cornix_soft_heal_update(&heal, host_down) == CORNIX_RECONNECT_SCHEDULE);
    assert(cornix_soft_heal_expired(&heal, host_down, &host_attempt) ==
           CORNIX_SOFT_HEAL_TARGET_HOST);
    assert(host_attempt == 1);

    assert(cornix_soft_heal_update(&heal, host_down) == CORNIX_RECONNECT_SCHEDULE);
    /* Host reconnects before kick #2 fires -> cancels timer and resets counter. */
    assert(cornix_soft_heal_update(&heal, INPUTS(.host_connected = true,
                                                 .peer_connected = true,
                                                 .recent_activity = true)) ==
           CORNIX_RECONNECT_CANCEL);
    assert(heal.host_kicks == 0);
}

int main(void) {
    test_startup_does_not_schedule();
    test_single_link_loss_uses_native_reconnect();
    test_dual_loss_schedules_recovery();
    test_idle_dual_loss_waits_for_activity();
    test_reconnect_cancels_recovery();
    test_expiry_recovers_only_once();
    test_stale_activity_keeps_pending_recovery();
    test_expiry_ignores_stale_activity();
    test_sleep_cancels_recovery();
    test_usb_active_does_not_schedule();
    test_usb_active_blocks_expiry();
    test_soft_heal_single_link_kicks_only_broken_side_and_caps_at_three();
    test_soft_heal_usb_suppresses_host_kick_but_heals_peer();
    test_soft_heal_host_escalates_attempts_and_cancels_on_reconnect();
    puts("reconnect policy tests passed");
    return 0;
}
