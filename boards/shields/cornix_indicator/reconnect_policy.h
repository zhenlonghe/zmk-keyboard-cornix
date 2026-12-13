#ifndef CORNIX_RECONNECT_POLICY_H
#define CORNIX_RECONNECT_POLICY_H

#include <stdbool.h>
#include <stdint.h>

enum cornix_reconnect_action {
    CORNIX_RECONNECT_NONE,
    CORNIX_RECONNECT_SCHEDULE,
    CORNIX_RECONNECT_CANCEL,
};

struct cornix_reconnect_policy {
    bool armed;
    bool pending;
};

struct cornix_reconnect_inputs {
    bool host_connected;
    bool peer_connected;
    bool usb_active;
    bool deep_sleeping;
    bool recent_activity;
};

#define CORNIX_SOFT_HEAL_MAX_KICKS 3U
#define CORNIX_SOFT_HEAL_FIRST_DELAY_MS 5000U
#define CORNIX_SOFT_HEAL_NEXT_DELAY_MS 10000U

enum cornix_soft_heal_target {
    CORNIX_SOFT_HEAL_TARGET_NONE = 0,
    CORNIX_SOFT_HEAL_TARGET_HOST = 1U << 0,
    CORNIX_SOFT_HEAL_TARGET_PEER = 1U << 1,
};

/*
 * Stage 1 lossless soft-healing (5 s, 15 s, 25 s):
 *   Unsticks single-link stalls (ZMK central.c's latched `is_scanning` flag or
 *   ble.c's unretried `bt_le_adv_start` failure) without dropping the healthy
 *   link or rebooting the MCU. Capped at 3 attempts per active session so an
 *   intentionally powered-off half or sleeping host rests quietly; returning
 *   after an idle gap grants one fresh attempt on the next keypress.
 */
struct cornix_soft_heal_policy {
    uint8_t host_kicks;
    uint8_t peer_kicks;
    bool pending;
    bool idle_lapsed;
};

static inline enum cornix_reconnect_action
cornix_reconnect_cancel_pending(struct cornix_reconnect_policy *policy) {
    bool was_pending = policy->pending;
    policy->pending = false;
    return was_pending ? CORNIX_RECONNECT_CANCEL : CORNIX_RECONNECT_NONE;
}

static inline enum cornix_reconnect_action
cornix_reconnect_policy_update(struct cornix_reconnect_policy *policy,
                               const struct cornix_reconnect_inputs *in) {
    /* Never reboot a sleeping keyboard or one with another working output path. */
    if (in->deep_sleeping || in->usb_active) {
        return cornix_reconnect_cancel_pending(policy);
    }

    if (in->host_connected && in->peer_connected) {
        policy->armed = true;
        return cornix_reconnect_cancel_pending(policy);
    }

    if (in->host_connected || in->peer_connected) {
        return cornix_reconnect_cancel_pending(policy);
    }

    /* Activity gates new scheduling only: an idle dual drop stays armed until
     * the next key press, while a recovery already pending keeps its timer even
     * if the activity window lapses during the delay.
     */
    if (!in->recent_activity) {
        return CORNIX_RECONNECT_NONE;
    }

    if (policy->armed && !policy->pending) {
        policy->pending = true;
        return CORNIX_RECONNECT_SCHEDULE;
    }

    return CORNIX_RECONNECT_NONE;
}

/* Activity gates scheduling only. Re-checking it here would silently drop a
 * recovery whose delay outlived the activity window, so a pending recovery
 * fires even if the user went idle while it waited.
 */
static inline bool cornix_reconnect_policy_expired(struct cornix_reconnect_policy *policy,
                                                   const struct cornix_reconnect_inputs *in) {
    if (!policy->armed || !policy->pending || in->host_connected || in->peer_connected ||
        in->usb_active || in->deep_sleeping) {
        policy->pending = false;
        return false;
    }

    policy->armed = false;
    policy->pending = false;
    return true;
}

static inline enum cornix_reconnect_action
cornix_soft_heal_cancel_pending(struct cornix_soft_heal_policy *heal) {
    bool was_pending = heal->pending;
    heal->pending = false;
    return was_pending ? CORNIX_RECONNECT_CANCEL : CORNIX_RECONNECT_NONE;
}

static inline uint32_t cornix_soft_heal_delay_ms(const struct cornix_soft_heal_policy *heal,
                                                 const struct cornix_reconnect_inputs *in) {
    bool first_host = (!in->host_connected && !in->usb_active && heal->host_kicks == 0U);
    bool first_peer = (!in->peer_connected && heal->peer_kicks == 0U);
    return (first_host || first_peer) ? CORNIX_SOFT_HEAL_FIRST_DELAY_MS
                                      : CORNIX_SOFT_HEAL_NEXT_DELAY_MS;
}

static inline enum cornix_reconnect_action
cornix_soft_heal_update(struct cornix_soft_heal_policy *heal,
                        const struct cornix_reconnect_inputs *in) {
    if (in->deep_sleeping) {
        return cornix_soft_heal_cancel_pending(heal);
    }

    if (in->host_connected || in->usb_active) {
        heal->host_kicks = 0U;
    }
    if (in->peer_connected) {
        heal->peer_kicks = 0U;
    }

    if (!in->recent_activity) {
        heal->idle_lapsed = true;
    } else if (heal->idle_lapsed) {
        heal->idle_lapsed = false;
        if (!in->host_connected && !in->usb_active &&
            heal->host_kicks >= CORNIX_SOFT_HEAL_MAX_KICKS) {
            heal->host_kicks = CORNIX_SOFT_HEAL_MAX_KICKS - 1U;
        }
        if (!in->peer_connected && heal->peer_kicks >= CORNIX_SOFT_HEAL_MAX_KICKS) {
            heal->peer_kicks = CORNIX_SOFT_HEAL_MAX_KICKS - 1U;
        }
    }

    bool need_host =
        !in->host_connected && !in->usb_active && (heal->host_kicks < CORNIX_SOFT_HEAL_MAX_KICKS);
    bool need_peer = !in->peer_connected && (heal->peer_kicks < CORNIX_SOFT_HEAL_MAX_KICKS);

    if (!need_host && !need_peer) {
        return cornix_soft_heal_cancel_pending(heal);
    }

    if (!in->recent_activity) {
        return CORNIX_RECONNECT_NONE;
    }

    if (!heal->pending) {
        heal->pending = true;
        return CORNIX_RECONNECT_SCHEDULE;
    }

    return CORNIX_RECONNECT_NONE;
}

static inline uint8_t cornix_soft_heal_expired(struct cornix_soft_heal_policy *heal,
                                               const struct cornix_reconnect_inputs *in,
                                               uint8_t *out_host_attempt) {
    if (out_host_attempt != 0) {
        *out_host_attempt = 0U;
    }
    if (!heal->pending || in->deep_sleeping) {
        heal->pending = false;
        return CORNIX_SOFT_HEAL_TARGET_NONE;
    }

    heal->pending = false;
    uint8_t targets = CORNIX_SOFT_HEAL_TARGET_NONE;

    if (!in->host_connected && !in->usb_active && heal->host_kicks < CORNIX_SOFT_HEAL_MAX_KICKS) {
        heal->host_kicks++;
        if (out_host_attempt != 0) {
            *out_host_attempt = heal->host_kicks;
        }
        targets |= CORNIX_SOFT_HEAL_TARGET_HOST;
    }

    if (!in->peer_connected && heal->peer_kicks < CORNIX_SOFT_HEAL_MAX_KICKS) {
        heal->peer_kicks++;
        targets |= CORNIX_SOFT_HEAL_TARGET_PEER;
    }

    return targets;
}

#endif
