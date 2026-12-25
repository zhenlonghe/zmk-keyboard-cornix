#include <assert.h>
#include <stdbool.h>
#include <stdio.h>

#include "boards/shields/cornix_indicator/split_params_policy.h"

static const struct cornix_split_params_config CFG = {
    .active = {.interval = 11, .latency = 2},
    .idle = {.interval = 35, .latency = 0},
};

static void test_settled_states_are_noop(void) {
    struct cornix_split_params next = {0};
    assert(!cornix_split_params_next(&CFG, CFG.active, false, &next));
    assert(!cornix_split_params_next(&CFG, CFG.idle, true, &next));
}

static void test_active_to_idle_uses_two_steps(void) {
    struct cornix_split_params next = {0};

    /* Step 1: drop peripheral latency to 0 without moving the interval/anchor. */
    assert(cornix_split_params_next(&CFG, CFG.active, true, &next));
    assert(next.interval == 11 && next.latency == 0);

    /* Step 2: once latency == 0 is confirmed, stretch the interval to 35. */
    assert(cornix_split_params_next(&CFG, next, true, &next));
    assert(next.interval == 35 && next.latency == 0);

    /* Settled at idle. */
    assert(!cornix_split_params_next(&CFG, next, true, &next));
}

static void test_idle_to_active_wakes_in_one_step(void) {
    struct cornix_split_params next = {0};

    /* Idle runs at latency 0, so waking jumps straight back to (11, 2). */
    assert(cornix_split_params_next(&CFG, CFG.idle, false, &next));
    assert(next.interval == 11 && next.latency == 2);
}

static void test_typing_mid_step1_restores_latency(void) {
    struct cornix_split_params next = {0};
    struct cornix_split_params mid = {.interval = 11, .latency = 0};

    /* User starts typing right as Step 1 (11, 0) lands: restore (11, 2). */
    assert(cornix_split_params_next(&CFG, mid, false, &next));
    assert(next.interval == 11 && next.latency == 2);
}

static void test_invariant_holds_for_any_nonzero_latency_interval_change(void) {
    struct cornix_split_params next = {0};
    struct cornix_split_params unexpected = {.interval = 35, .latency = 2};

    /* Even from an unexpected (35, 2) state, waking must zero latency first. */
    assert(cornix_split_params_next(&CFG, unexpected, false, &next));
    assert(next.interval == 35 && next.latency == 0);

    assert(cornix_split_params_next(&CFG, next, false, &next));
    assert(next.interval == 11 && next.latency == 2);
}

static void test_rejection_or_timeout_keeps_retrying_with_capped_backoff(void) {
    struct cornix_split_params next = {0};
    struct cornix_split_params mid = {.interval = 11, .latency = 0};

    /* Active wake retry backoff caps at 1000 ms and never stops returning true. */
    assert(cornix_split_params_retry_delay_ms(0, false) == 250);
    assert(cornix_split_params_retry_delay_ms(1, false) == 500);
    assert(cornix_split_params_retry_delay_ms(2, false) == 1000);
    assert(cornix_split_params_retry_delay_ms(25, false) == 1000);
    assert(cornix_split_params_next(&CFG, CFG.idle, false, &next));
    assert(next.interval == 11 && next.latency == 2);

    /* Idle Step 2 rejection/timeout from intermediate (11, 0) keeps re-issuing
     * (35, 0) with backoff capped at 4000 ms rather than getting stranded.
     */
    assert(cornix_split_params_retry_delay_ms(0, true) == 250);
    assert(cornix_split_params_retry_delay_ms(1, true) == 500);
    assert(cornix_split_params_retry_delay_ms(2, true) == 1000);
    assert(cornix_split_params_retry_delay_ms(3, true) == 2000);
    assert(cornix_split_params_retry_delay_ms(4, true) == 4000);
    assert(cornix_split_params_retry_delay_ms(50, true) == 4000);
    assert(cornix_split_params_next(&CFG, mid, true, &next));
    assert(next.interval == 35 && next.latency == 0);
}

static void test_only_typing_params_count_as_central_active(void) {
    assert(cornix_split_params_central_active(CFG.active));
    assert(!cornix_split_params_central_active(CFG.idle));
    /* Step 1 of going idle, and the dongle's constant 7.5 ms / latency 5. */
    assert(!cornix_split_params_central_active(
        (struct cornix_split_params){.interval = 11, .latency = 0}));
    assert(!cornix_split_params_central_active(
        (struct cornix_split_params){.interval = 6, .latency = 5}));
}

int main(void) {
    test_settled_states_are_noop();
    test_active_to_idle_uses_two_steps();
    test_idle_to_active_wakes_in_one_step();
    test_typing_mid_step1_restores_latency();
    test_invariant_holds_for_any_nonzero_latency_interval_change();
    test_rejection_or_timeout_keeps_retrying_with_capped_backoff();
    test_only_typing_params_count_as_central_active();
    puts("split params policy tests passed");
    return 0;
}
