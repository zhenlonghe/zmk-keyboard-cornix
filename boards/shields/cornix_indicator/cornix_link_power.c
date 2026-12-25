/*
 * Cornix central BLE split-link power manager (cornix_left only):
 *
 *   1. Two-step idle split-link scaling with persistent recovery:
 *      As BLE central the left half cannot use peripheral latency to skip
 *      split connection events. After CONFIG_ZMK_IDLE_TIMEOUT (30 s) of
 *      inactivity, stretch the split link from typing timing (13.75 ms /
 *      latency 2 = 41.25 ms forced sync) to SLOW_INTERVAL / SLOW_LATENCY
 *      (43.75 ms / latency 0 = 43.75 ms forced sync, coprime to 15 ms host
 *      HID intervals). Right-half forced-sync drift budget (~45 ms for RC
 *      LFCLK) is preserved while central split radio wakeups drop >3x.
 *
 *      Transitions obey split_params_policy.h's invariant: never change
 *      `interval` while `latency > 0`. ACTIVE -> IDLE drops latency to 0
 *      first (no anchor shift), waits for `le_param_updated` confirming
 *      `latency == 0`, then stretches the interval while the right half
 *      listens on 6/6 events (`instant_latency == 0`). Every in-flight
 *      request arms a 1 s watchdog timer, and any HCI error, controller
 *      rejection, or timeout retries with capped exponential backoff (<= 1 s
 *      when waking to ACTIVE, <= 4 s when entering IDLE) until settled so
 *      the link can never stall in an intermediate or slow state.
 *
 *   2. Split-link-only fast-guarded dynamic TX power:
 *      Modulates TX power strictly on the split link (BT_CONN_ROLE_CENTRAL),
 *      where cornix_right uses identical E73 hardware fixed at +8 dBm so
 *      path loss is symmetric. Host links (unknown peer TX power),
 *      advertising, scanning, and fresh connections stay at +8 dBm.
 *
 *      While TX power is reduced (< +8 dBm), cornix_ll_health.c checks
 *      controller RX packet freshness and supervision misses every 250 ms
 *      (8x faster than the 2 s split supervision timeout) without HCI
 *      traffic, blasting back to +8 dBm immediately on blackout or fade.
 *      Step-down advances only on a 5 s cadence (3 x 5 s = 15 s).
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/hci_vs.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/spinlock.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>

#include <zmk/activity.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/workqueue.h>

#include "cornix_diag.h"
#include "cornix_ll_health.h"
#include "split_params_policy.h"
#include "tx_power_policy.h"

LOG_MODULE_REGISTER(cornix_link_power, CONFIG_ZMK_LOG_LEVEL);

/* 35 x 1.25 ms = 43.75 ms: <= 45 ms RC-LFCLK sync budget, gcd(35, 12) = 1
 * against 15 ms (12-unit) macOS HID intervals.
 */
#define SLOW_INTERVAL 35
#define SLOW_LATENCY 0

/* Keep fresh split links on fast typing timing long enough for ZMK's GATT
 * discovery and CCC subscriptions to finish before stretching to idle.
 */
#define RECONNECT_APPLY_DELAY_MS 2000

/* Watchdog for an accepted LLCP connection update (~100-350 ms normal air
 * completion). If `le_param_updated` has not fired within 1 s, re-issue.
 */
#define PARAM_IN_FLIGHT_TIMEOUT_MS 1000

/* Slow cadence for step-down sampling (3 x 5 s = 15 s); fast RAM-only guard
 * cadence while TX power < +8 dBm (250 ms vs 2000 ms supervision timeout).
 */
#define TX_PWR_SLOW_POLL_MS 5000
#define TX_PWR_FAST_POLL_MS 250

#if IS_ENABLED(CONFIG_BOARD_CORNIX_LEFT)
BUILD_ASSERT(IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI) &&
                 IS_ENABLED(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL) &&
                 IS_ENABLED(CONFIG_BT_LL_SW_SPLIT),
             "cornix_left expects ll_sw_split with per-connection RSSI and dynamic TX power");
BUILD_ASSERT(CONFIG_ZMK_SPLIT_BLE_PREF_INT == CORNIX_SPLIT_ACTIVE_INTERVAL &&
                 CONFIG_ZMK_SPLIT_BLE_PREF_LATENCY == CORNIX_SPLIT_ACTIVE_LATENCY,
             "update CORNIX_SPLIT_ACTIVE_* in split_params_policy.h with the split preferences");
#endif

static const struct cornix_split_params_config SPLIT_CFG = {
    .active =
        {
            .interval = CONFIG_ZMK_SPLIT_BLE_PREF_INT,
            .latency = CONFIG_ZMK_SPLIT_BLE_PREF_LATENCY,
        },
    .idle =
        {
            .interval = SLOW_INTERVAL,
            .latency = SLOW_LATENCY,
        },
};

struct link_slot {
    uint16_t gen;
    uint16_t req_seq;
    bool param_in_flight;
    int8_t last_rssi_dbm;
    int64_t grace_until_ms;
    int64_t param_in_flight_until_ms;
    int64_t next_step_down_ms;
    struct cornix_split_params last_req;
    struct cornix_tx_power_state tx_pwr;
};

static struct k_spinlock slot_lock;
static struct link_slot slots[CONFIG_BT_MAX_CONN];

static atomic_t want_idle;
static atomic_t deep_sleeping;
static atomic_t param_retries;
static atomic_t split_disconnect_count;

static void split_param_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(split_param_work, split_param_work_handler);

#if IS_ENABLED(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL) && IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
static void tx_pwr_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(tx_pwr_work, tx_pwr_work_handler);
#endif

static bool is_split_conn(struct bt_conn *conn, struct bt_conn_info *info) {
    return bt_conn_get_info(conn, info) == 0 && info->role == BT_CONN_ROLE_CENTRAL &&
           info->state == BT_CONN_STATE_CONNECTED;
}

static void record_min_timer(int64_t *min_ms, int64_t candidate_ms) {
    if (candidate_ms < 1) {
        candidate_ms = 1;
    }
    if (*min_ms == 0 || candidate_ms < *min_ms) {
        *min_ms = candidate_ms;
    }
}

static void schedule_split_param(k_timeout_t delay, bool reset_retries) {
    if (reset_retries) {
        atomic_set(&param_retries, 0);
    }
    k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &split_param_work, delay);
}

struct split_apply_ctx {
    int64_t now_ms;
    int64_t min_timer_ms;
    bool want_idle;
    bool need_retry;
};

static void apply_split_param_to_conn(struct bt_conn *conn, void *data) {
    struct split_apply_ctx *ctx = data;
    struct bt_conn_info info;

    if (!is_split_conn(conn, &info)) {
        return;
    }

    uint8_t idx = bt_conn_index(conn);
    if (idx >= CONFIG_BT_MAX_CONN) {
        return;
    }

    struct cornix_split_params cur = {
        .interval = info.le.interval,
        .latency = info.le.latency,
    };
    struct cornix_split_params next = {0};
    bool need_update = cornix_split_params_next(&SPLIT_CFG, cur, ctx->want_idle, &next);

    k_spinlock_key_t key = k_spin_lock(&slot_lock);
    if (!need_update) {
        slots[idx].param_in_flight = false;
        slots[idx].param_in_flight_until_ms = 0;
        k_spin_unlock(&slot_lock, key);
        return;
    }

    /* Defer idle slowdown until post-connect GATT discovery finishes; active
     * typing updates bypass the grace window immediately.
     */
    if (ctx->want_idle && ctx->now_ms < slots[idx].grace_until_ms) {
        record_min_timer(&ctx->min_timer_ms, slots[idx].grace_until_ms - ctx->now_ms);
        k_spin_unlock(&slot_lock, key);
        return;
    }

    /* Keep the in-flight watchdog armed while waiting for an active LLCP
     * update to reach its instant rather than stacking duplicate procedures.
     */
    if (slots[idx].param_in_flight && ctx->now_ms < slots[idx].param_in_flight_until_ms) {
        record_min_timer(&ctx->min_timer_ms, slots[idx].param_in_flight_until_ms - ctx->now_ms);
        k_spin_unlock(&slot_lock, key);
        return;
    }

    bool timed_out = slots[idx].param_in_flight;
    uint16_t gen = slots[idx].gen;
    uint16_t seq = ++slots[idx].req_seq;
    slots[idx].last_req = next;
    slots[idx].param_in_flight = true;
    slots[idx].param_in_flight_until_ms = ctx->now_ms + PARAM_IN_FLIGHT_TIMEOUT_MS;
    k_spin_unlock(&slot_lock, key);

    if (timed_out) {
        LOG_WRN("Split param update timed out at %u/%u; retrying %u/%u", cur.interval, cur.latency,
                next.interval, next.latency);
    }

    struct bt_le_conn_param param = BT_LE_CONN_PARAM_INIT(
        next.interval, next.interval, next.latency, CONFIG_ZMK_SPLIT_BLE_PREF_TIMEOUT);

    int err = bt_conn_le_param_update(conn, &param);
    if (err == 0 || err == -EALREADY) {
        key = k_spin_lock(&slot_lock);
        if (slots[idx].gen == gen && slots[idx].req_seq == seq && slots[idx].param_in_flight) {
            record_min_timer(&ctx->min_timer_ms, PARAM_IN_FLIGHT_TIMEOUT_MS);
        }
        k_spin_unlock(&slot_lock, key);
        LOG_DBG("Split param step (%u, %u) -> (%u, %u)", cur.interval, cur.latency, next.interval,
                next.latency);
    } else {
        key = k_spin_lock(&slot_lock);
        if (slots[idx].gen == gen && slots[idx].req_seq == seq) {
            slots[idx].param_in_flight = false;
            slots[idx].param_in_flight_until_ms = 0;
        }
        k_spin_unlock(&slot_lock, key);
        LOG_WRN("Split param update to %u/%u failed (%d); retrying", next.interval, next.latency,
                err);
        ctx->need_retry = true;
    }
}

static void split_param_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    if (atomic_get(&deep_sleeping)) {
        return;
    }

    struct split_apply_ctx ctx = {
        .now_ms = k_uptime_get(),
        .want_idle = atomic_get(&want_idle) != 0,
    };
    bt_conn_foreach(BT_CONN_TYPE_LE, apply_split_param_to_conn, &ctx);

    if (ctx.need_retry) {
        uint32_t attempt = (uint32_t)atomic_inc(&param_retries);
        int64_t retry_ms = cornix_split_params_retry_delay_ms(attempt, ctx.want_idle);
        record_min_timer(&ctx.min_timer_ms, retry_ms);
    }

    if (ctx.min_timer_ms > 0 && !atomic_get(&deep_sleeping)) {
        schedule_split_param(K_MSEC(ctx.min_timer_ms), false);
    }
}

#if IS_ENABLED(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL) && IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
static int write_conn_tx_power(uint16_t handle, int8_t dbm, int8_t *out_selected) {
    struct bt_hci_cp_vs_write_tx_power_level *cp;
    struct bt_hci_rp_vs_write_tx_power_level *rp;
    struct net_buf *buf, *rsp = NULL;

    buf = bt_hci_cmd_create(BT_HCI_OP_VS_WRITE_TX_POWER_LEVEL, sizeof(*cp));
    if (!buf) {
        return -ENOBUFS;
    }

    cp = net_buf_add(buf, sizeof(*cp));
    cp->handle_type = BT_HCI_VS_LL_HANDLE_TYPE_CONN;
    cp->handle = sys_cpu_to_le16(handle);
    cp->tx_power_level = dbm;

    int err = bt_hci_cmd_send_sync(BT_HCI_OP_VS_WRITE_TX_POWER_LEVEL, buf, &rsp);
    if (err) {
        return err;
    }

    rp = (void *)rsp->data;
    uint8_t status = rp->status;
    *out_selected = rp->selected_tx_power;
    net_buf_unref(rsp);

    return status ? -EIO : 0;
}

struct tx_pwr_poll_ctx {
    int64_t now_ms;
    uint8_t split_conns;
    bool need_fast_guard;
};

static void poll_split_tx_power(struct bt_conn *conn, void *data) {
    struct tx_pwr_poll_ctx *ctx = data;
    struct bt_conn_info info;

    /* Dynamic TX power is restricted strictly to the split link (role ==
     * CENTRAL), where cornix_right transmits at a known fixed +8 dBm. Host
     * links have unknown peer TX power and always stay at +8 dBm.
     */
    if (!is_split_conn(conn, &info)) {
        return;
    }

    ctx->split_conns++;

    uint8_t idx = bt_conn_index(conn);
    if (idx >= CONFIG_BT_MAX_CONN) {
        return;
    }

    uint16_t handle = 0;
    if (bt_hci_get_conn_handle(conn, &handle) != 0) {
        return;
    }

    k_spinlock_key_t key = k_spin_lock(&slot_lock);
    if (slots[idx].gen == 0) {
        slots[idx].gen = 1;
        slots[idx].next_step_down_ms = ctx->now_ms + TX_PWR_SLOW_POLL_MS;
        cornix_tx_power_reset(&slots[idx].tx_pwr);
    }
    uint16_t gen = slots[idx].gen;
    struct cornix_tx_power_state st = slots[idx].tx_pwr;
    bool allow_step_down = (ctx->now_ms >= slots[idx].next_step_down_ms);
    if (allow_step_down) {
        slots[idx].next_step_down_ms = ctx->now_ms + TX_PWR_SLOW_POLL_MS;
    }
    k_spin_unlock(&slot_lock, key);

    struct cornix_ll_conn_health health = {0};
    if (!cornix_ll_sample_conn_health(handle, &health)) {
        if (st.current_dbm < CORNIX_TX_PWR_DEFAULT_DBM) {
            ctx->need_fast_guard = true;
        }
        return;
    }

    struct cornix_tx_power_sample sample = {
        .rssi = health.rssi,
        .has_fresh_rssi = health.has_fresh_rssi,
        .link_stalled = health.link_stalled,
        .allow_step_down = allow_step_down,
    };

    int8_t target_dbm = st.current_dbm;
    bool changed = cornix_tx_power_update(&st, &sample, &target_dbm);
    if (!changed) {
        key = k_spin_lock(&slot_lock);
        if (slots[idx].gen == gen) {
            slots[idx].tx_pwr = st;
            if (health.has_fresh_rssi && !health.link_stalled) {
                slots[idx].last_rssi_dbm = health.rssi;
            } else if (health.link_stalled) {
                slots[idx].last_rssi_dbm = -127;
            }
        }
        k_spin_unlock(&slot_lock, key);
        if (st.current_dbm < CORNIX_TX_PWR_DEFAULT_DBM) {
            ctx->need_fast_guard = true;
        }
        return;
    }

    int8_t selected_dbm = target_dbm;
    if (write_conn_tx_power(handle, target_dbm, &selected_dbm) != 0) {
        /* Leave current_dbm untouched and retry on the 250 ms fast guard. */
        key = k_spin_lock(&slot_lock);
        if (slots[idx].gen == gen) {
            slots[idx].tx_pwr.strong_streak = 0;
        }
        k_spin_unlock(&slot_lock, key);
        ctx->need_fast_guard = true;
        return;
    }

    st.current_dbm = selected_dbm;
    key = k_spin_lock(&slot_lock);
    if (slots[idx].gen == gen) {
        slots[idx].tx_pwr = st;
        slots[idx].next_step_down_ms = ctx->now_ms + TX_PWR_SLOW_POLL_MS;
        slots[idx].last_rssi_dbm =
            (health.has_fresh_rssi && !health.link_stalled) ? health.rssi : -127;
    }
    k_spin_unlock(&slot_lock, key);

    if (selected_dbm < CORNIX_TX_PWR_DEFAULT_DBM) {
        ctx->need_fast_guard = true;
    }

    LOG_DBG("Split conn %u RSSI %d (fresh=%d stalled=%d) -> TX %d dBm", idx, health.rssi,
            health.has_fresh_rssi, health.link_stalled, selected_dbm);
}

static void tx_pwr_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    if (atomic_get(&deep_sleeping)) {
        return;
    }

    struct tx_pwr_poll_ctx ctx = {
        .now_ms = k_uptime_get(),
    };
    bt_conn_foreach(BT_CONN_TYPE_LE, poll_split_tx_power, &ctx);

    if (ctx.split_conns > 0 && !atomic_get(&deep_sleeping)) {
        int32_t next_ms = ctx.need_fast_guard ? TX_PWR_FAST_POLL_MS : TX_PWR_SLOW_POLL_MS;
        k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &tx_pwr_work,
                                    K_MSEC(next_ms));
    }
}
#endif /* CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL && CONFIG_BT_CTLR_CONN_RSSI */

static void on_connected(struct bt_conn *conn, uint8_t err) {
    if (err != 0) {
        return;
    }

    struct bt_conn_info info;
    bool split = is_split_conn(conn, &info);
    int64_t now = k_uptime_get();

    uint8_t idx = bt_conn_index(conn);
    if (idx < CONFIG_BT_MAX_CONN) {
        k_spinlock_key_t key = k_spin_lock(&slot_lock);
        slots[idx].gen++;
        if (slots[idx].gen == 0) {
            slots[idx].gen = 1;
        }
        slots[idx].req_seq = 0;
        slots[idx].param_in_flight = false;
        slots[idx].last_rssi_dbm = -127;
        slots[idx].grace_until_ms = now + RECONNECT_APPLY_DELAY_MS;
        slots[idx].param_in_flight_until_ms = 0;
        slots[idx].next_step_down_ms = now + TX_PWR_SLOW_POLL_MS;
        slots[idx].last_req = (struct cornix_split_params){0};
        cornix_tx_power_reset(&slots[idx].tx_pwr);
        k_spin_unlock(&slot_lock, key);
    }

    if (!split || atomic_get(&deep_sleeping)) {
        return;
    }

#if IS_ENABLED(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL) && IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &tx_pwr_work,
                              K_MSEC(TX_PWR_SLOW_POLL_MS));
#endif

    if (atomic_get(&want_idle)) {
        schedule_split_param(K_MSEC(RECONNECT_APPLY_DELAY_MS), true);
    }
}

static void on_disconnected(struct bt_conn *conn, uint8_t reason) {
    ARG_UNUSED(reason);

    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_CENTRAL) {
        atomic_inc(&split_disconnect_count);
    }

    uint8_t idx = bt_conn_index(conn);
    if (idx < CONFIG_BT_MAX_CONN) {
        k_spinlock_key_t key = k_spin_lock(&slot_lock);
        slots[idx].gen++;
        if (slots[idx].gen == 0) {
            slots[idx].gen = 1;
        }
        slots[idx].req_seq = 0;
        slots[idx].param_in_flight = false;
        slots[idx].last_rssi_dbm = -127;
        slots[idx].grace_until_ms = 0;
        slots[idx].param_in_flight_until_ms = 0;
        slots[idx].next_step_down_ms = 0;
        slots[idx].last_req = (struct cornix_split_params){0};
        cornix_tx_power_reset(&slots[idx].tx_pwr);
        k_spin_unlock(&slot_lock, key);
    }
}

static void on_le_param_updated(struct bt_conn *conn, uint16_t interval, uint16_t latency,
                                uint16_t timeout) {
    ARG_UNUSED(timeout);
    struct bt_conn_info info;

    if (!is_split_conn(conn, &info)) {
        return;
    }

    uint8_t idx = bt_conn_index(conn);
    bool req_landed = false;
    if (idx < CONFIG_BT_MAX_CONN) {
        k_spinlock_key_t key = k_spin_lock(&slot_lock);
        slots[idx].param_in_flight = false;
        slots[idx].param_in_flight_until_ms = 0;
        slots[idx].req_seq++;
        req_landed = (slots[idx].last_req.interval == interval &&
                      slots[idx].last_req.latency == latency);
        k_spin_unlock(&slot_lock, key);
    }

    if (atomic_get(&deep_sleeping)) {
        return;
    }

    struct cornix_split_params cur = {.interval = interval, .latency = latency};
    struct cornix_split_params next = {0};
    bool want = atomic_get(&want_idle) != 0;
    if (!cornix_split_params_next(&SPLIT_CFG, cur, want, &next)) {
        /* Target reached: clear retries and disarm any pending watchdog. */
        schedule_split_param(K_NO_WAIT, true);
        return;
    }

    if (req_landed) {
        /* Step 1 (latency -> 0) landed, or want_idle flipped mid-flight: advance immediately. */
        schedule_split_param(K_NO_WAIT, true);
    } else {
        uint32_t attempt = (uint32_t)atomic_inc(&param_retries);
        uint32_t delay_ms = cornix_split_params_retry_delay_ms(attempt, want);
        LOG_WRN("Split param update rejected (still %u/%u); retry in %u ms", interval, latency,
                delay_ms);
        schedule_split_param(K_MSEC(delay_ms), false);
    }
}

BT_CONN_CB_DEFINE(cornix_link_power_conn_cb) = {
    .connected = on_connected,
    .disconnected = on_disconnected,
    .le_param_updated = on_le_param_updated,
};

static int link_power_listener(const zmk_event_t *eh) {
    const struct zmk_activity_state_changed *activity = as_zmk_activity_state_changed(eh);
    if (activity == NULL) {
        return ZMK_EV_EVENT_BUBBLE;
    }

    if (activity->state == ZMK_ACTIVITY_SLEEP) {
        atomic_set(&deep_sleeping, 1);
        k_work_cancel_delayable(&split_param_work);
#if IS_ENABLED(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL) && IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
        k_work_cancel_delayable(&tx_pwr_work);
#endif
        return ZMK_EV_EVENT_BUBBLE;
    }

    bool was_sleeping = atomic_set(&deep_sleeping, 0) != 0;
    bool now_idle = (activity->state == ZMK_ACTIVITY_IDLE);
    bool idle_changed = (atomic_set(&want_idle, now_idle ? 1 : 0) != (now_idle ? 1 : 0));

    if (idle_changed || was_sleeping) {
        schedule_split_param(K_NO_WAIT, true);
    }
#if IS_ENABLED(CONFIG_BT_CTLR_TX_PWR_DYNAMIC_CONTROL) && IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
    if (was_sleeping) {
        k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &tx_pwr_work,
                                  K_MSEC(TX_PWR_FAST_POLL_MS));
    }
#endif

    return ZMK_EV_EVENT_BUBBLE;
}

static void collect_split_telemetry_cb(struct bt_conn *conn, void *data) {
    struct cornix_split_link_telemetry *out = data;
    struct bt_conn_info info;

    if (out->connected || !is_split_conn(conn, &info)) {
        return;
    }

    out->connected = true;
    out->interval_units = info.le.interval;
    out->latency = info.le.latency;
    out->timeout_10ms = info.le.timeout;

    uint8_t idx = bt_conn_index(conn);
    if (idx < CONFIG_BT_MAX_CONN) {
        k_spinlock_key_t key = k_spin_lock(&slot_lock);
        out->tx_power_dbm =
            (slots[idx].gen != 0) ? slots[idx].tx_pwr.current_dbm : CORNIX_TX_PWR_DEFAULT_DBM;
        out->rssi_dbm = (slots[idx].gen != 0) ? slots[idx].last_rssi_dbm : -127;
        k_spin_unlock(&slot_lock, key);
    }

    if (out->rssi_dbm == -127) {
        uint16_t handle = 0;
        int8_t peek = -127;
        if (bt_hci_get_conn_handle(conn, &handle) == 0 && cornix_ll_peek_conn_rssi(handle, &peek)) {
            out->rssi_dbm = peek;
        }
    }
}

void cornix_link_power_get_telemetry(struct cornix_split_link_telemetry *out) {
    *out = (struct cornix_split_link_telemetry){
        .idle_mode = atomic_get(&want_idle) != 0,
        .tx_power_dbm = CORNIX_TX_PWR_DEFAULT_DBM,
        .rssi_dbm = -127,
        .disconnect_count = (uint16_t)MIN(atomic_get(&split_disconnect_count), UINT16_MAX),
    };
    bt_conn_foreach(BT_CONN_TYPE_LE, collect_split_telemetry_cb, out);
}

ZMK_LISTENER(cornix_link_power, link_power_listener);
ZMK_SUBSCRIPTION(cornix_link_power, zmk_activity_state_changed);
