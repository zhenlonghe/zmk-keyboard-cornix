/*
 * Central-only diagnostic GATT service (`cornix_left`):
 *   - Crash-log characteristic (`tools/cornix-battery.swift --crashes`)
 *   - Full dual-half telemetry characteristic (`tools/cornix-battery.swift --diag`),
 *     aggregating local battery mV / firmware / crash log / split & host BLE
 *     link health with cached telemetry fetched over GATT from `cornix_right`.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include <hal/nrf_power.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/hci.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/byteorder.h>

#include <zmk/activity.h>
#include <zmk/battery.h>
#include <zmk/ble.h>
#include <zmk/workqueue.h>

#if IS_ENABLED(CONFIG_ZMK_USB)
#include <zmk/usb.h>
#endif

#include "cornix_diag.h"
#include "cornix_ll_health.h"
#include "cornix_recovery.h"

LOG_MODULE_REGISTER(cornix_diag, CONFIG_ZMK_LOG_LEVEL);

/* Header + the newest 15 records (484 B); kept <= 512 B ATT attribute limit. */
#define CRASH_LOG_READ_RECORDS 15

/* Wait until ZMK's own split GATT service discovery & CCC subscriptions settle. */
#define PEER_DIAG_INITIAL_DELAY_MS 3000
#define PEER_DIAG_RETRY_DELAY_MS 2000
#define PEER_DIAG_ACTIVE_REFRESH_MS 60000
#define PEER_DIAG_MIN_ONDEMAND_GAP_MS 5000

BUILD_ASSERT(4 + CRASH_LOG_READ_RECORDS * sizeof(struct cornix_crash_record) <=
                 BT_ATT_MAX_ATTRIBUTE_LEN,
             "crash log GATT payload exceeds the ATT max attribute length");
BUILD_ASSERT(sizeof(struct cornix_host_diag_report) <= BT_ATT_MAX_ATTRIBUTE_LEN,
             "host diag GATT payload exceeds the ATT max attribute length");

#if DT_HAS_CHOSEN(zmk_battery)
static const struct device *const battery_dev = DEVICE_DT_GET(DT_CHOSEN(zmk_battery));
#endif

static const struct bt_uuid_128 peer_diag_char_uuid = BT_UUID_INIT_128(CORNIX_PEER_DIAG_CHAR_UUID);

K_MUTEX_DEFINE(peer_cache_mutex);
static struct cornix_peer_diag_packet cached_peer;
static bool cached_peer_seen;
static int64_t cached_peer_sync_ms;

static atomic_t peer_req_in_flight;
static atomic_t peer_svc_missing;
static uint16_t peer_value_handle;

static struct bt_gatt_discover_params peer_disc_params;
static struct bt_gatt_read_params peer_read_params;
static uint8_t peer_rx_buf[sizeof(struct cornix_peer_diag_packet)];
static size_t peer_rx_len;

static void peer_fetch_work_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(peer_fetch_work, peer_fetch_work_handler);

static void schedule_peer_fetch(k_timeout_t delay) {
    k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &peer_fetch_work, delay);
}

static void find_split_conn_cb(struct bt_conn *conn, void *data) {
    struct bt_conn **out = data;
    struct bt_conn_info info;

    if (*out != NULL) {
        return;
    }
    if (bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_CENTRAL &&
        info.state == BT_CONN_STATE_CONNECTED) {
        *out = bt_conn_ref(conn);
    }
}

static void commit_peer_rx_packet(void) {
    if (peer_rx_len < offsetof(struct cornix_peer_diag_packet, crashes)) {
        return;
    }

    struct cornix_peer_diag_packet tmp;
    memset(&tmp, 0, sizeof(tmp));
    memcpy(&tmp, peer_rx_buf, MIN(peer_rx_len, sizeof(tmp)));

    if (tmp.version != CORNIX_DIAG_VERSION || tmp.crash_count > CORNIX_PEER_CRASH_MAX) {
        return;
    }
    size_t expected = offsetof(struct cornix_peer_diag_packet, crashes) +
                      tmp.crash_count * sizeof(struct cornix_crash_record);
    if (peer_rx_len < expected) {
        return;
    }

    k_mutex_lock(&peer_cache_mutex, K_FOREVER);
    cached_peer = tmp;
    cached_peer_seen = true;
    cached_peer_sync_ms = k_uptime_get();
    k_mutex_unlock(&peer_cache_mutex);
}

static uint8_t peer_read_cb(struct bt_conn *conn, uint8_t err, struct bt_gatt_read_params *params,
                            const void *data, uint16_t length) {
    ARG_UNUSED(conn);
    ARG_UNUSED(params);

    if (err != 0) {
        LOG_DBG("Peer diag read failed (att err 0x%02x)", err);
        atomic_set(&peer_req_in_flight, 0);
        return BT_GATT_ITER_STOP;
    }

    if (data == NULL) {
        commit_peer_rx_packet();
        atomic_set(&peer_req_in_flight, 0);
        if (zmk_activity_get_state() == ZMK_ACTIVITY_ACTIVE) {
            schedule_peer_fetch(K_MSEC(PEER_DIAG_ACTIVE_REFRESH_MS));
        }
        return BT_GATT_ITER_STOP;
    }

    size_t room = sizeof(peer_rx_buf) - peer_rx_len;
    size_t copy = MIN((size_t)length, room);
    memcpy(peer_rx_buf + peer_rx_len, data, copy);
    peer_rx_len += copy;

    if (peer_rx_len >= sizeof(peer_rx_buf)) {
        commit_peer_rx_packet();
        atomic_set(&peer_req_in_flight, 0);
        return BT_GATT_ITER_STOP;
    }

    return BT_GATT_ITER_CONTINUE;
}

static uint8_t peer_discover_cb(struct bt_conn *conn, const struct bt_gatt_attr *attr,
                                struct bt_gatt_discover_params *params) {
    ARG_UNUSED(conn);
    ARG_UNUSED(params);

    if (attr == NULL) {
        atomic_set(&peer_svc_missing, 1);
        atomic_set(&peer_req_in_flight, 0);
        return BT_GATT_ITER_STOP;
    }

    const struct bt_gatt_chrc *chrc = attr->user_data;
    peer_value_handle = chrc->value_handle;
    atomic_set(&peer_req_in_flight, 0);
    schedule_peer_fetch(K_NO_WAIT);
    return BT_GATT_ITER_STOP;
}

static void peer_fetch_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    if (zmk_activity_get_state() == ZMK_ACTIVITY_SLEEP || atomic_get(&peer_svc_missing)) {
        return;
    }

    struct bt_conn *conn = NULL;
    bt_conn_foreach(BT_CONN_TYPE_LE, find_split_conn_cb, &conn);
    if (conn == NULL) {
        return;
    }

    if (bt_conn_get_security(conn) < BT_SECURITY_L2) {
        bt_conn_unref(conn);
        schedule_peer_fetch(K_MSEC(PEER_DIAG_RETRY_DELAY_MS));
        return;
    }

    if (!atomic_cas(&peer_req_in_flight, 0, 1)) {
        bt_conn_unref(conn);
        return;
    }

    int err;
    if (peer_value_handle == 0) {
        memset(&peer_disc_params, 0, sizeof(peer_disc_params));
        peer_disc_params.uuid = &peer_diag_char_uuid.uuid;
        peer_disc_params.func = peer_discover_cb;
        peer_disc_params.start_handle = 0x0001;
        peer_disc_params.end_handle = 0xffff;
        peer_disc_params.type = BT_GATT_DISCOVER_CHARACTERISTIC;
        err = bt_gatt_discover(conn, &peer_disc_params);
    } else {
        peer_rx_len = 0;
        memset(&peer_read_params, 0, sizeof(peer_read_params));
        peer_read_params.func = peer_read_cb;
        peer_read_params.handle_count = 1;
        peer_read_params.single.handle = peer_value_handle;
        peer_read_params.single.offset = 0;
        err = bt_gatt_read(conn, &peer_read_params);
    }

    if (err != 0) {
        atomic_set(&peer_req_in_flight, 0);
        schedule_peer_fetch(K_MSEC(PEER_DIAG_RETRY_DELAY_MS));
    }

    bt_conn_unref(conn);
}

static void diag_bt_connected(struct bt_conn *conn, uint8_t err) {
    if (err != 0) {
        return;
    }

    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_CENTRAL) {
        peer_value_handle = 0;
        atomic_set(&peer_svc_missing, 0);
        atomic_set(&peer_req_in_flight, 0);
        schedule_peer_fetch(K_MSEC(PEER_DIAG_INITIAL_DELAY_MS));
    }
}

static void diag_bt_disconnected(struct bt_conn *conn, uint8_t reason) {
    ARG_UNUSED(reason);

    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_CENTRAL) {
        peer_value_handle = 0;
        atomic_set(&peer_svc_missing, 0);
        atomic_set(&peer_req_in_flight, 0);
        k_work_cancel_delayable(&peer_fetch_work);
    }
}

static void diag_bt_security_changed(struct bt_conn *conn, bt_security_t level,
                                     enum bt_security_err err) {
    if (err != 0 || level < BT_SECURITY_L2) {
        return;
    }

    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) == 0 && info.role == BT_CONN_ROLE_CENTRAL) {
        schedule_peer_fetch(K_MSEC(PEER_DIAG_INITIAL_DELAY_MS));
    }
}

BT_CONN_CB_DEFINE(cornix_diag_conn_cb) = {
    .connected = diag_bt_connected,
    .disconnected = diag_bt_disconnected,
    .security_changed = diag_bt_security_changed,
};

static ssize_t read_crash_log(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                              uint16_t len, uint16_t offset) {
    static uint8_t out[4 + CRASH_LOG_READ_RECORDS * sizeof(struct cornix_crash_record)];
    size_t n = cornix_crash_log_read(out, sizeof(out));

    return bt_gatt_attr_read(conn, attr, buf, len, offset, out, n);
}

static size_t build_host_diag_report(struct bt_conn *host_conn,
                                     struct cornix_host_diag_report *rep) {
    memset(rep, 0, sizeof(*rep));
    rep->version = CORNIX_DIAG_VERSION;

    int64_t now_ms = k_uptime_get();
    uint8_t flags = 0;

#if IS_ENABLED(CONFIG_ZMK_USB)
    if (zmk_usb_is_hid_ready()) {
        flags |= CORNIX_DIAG_FLAG_USB_HID_READY;
    }
#endif
    if (nrf_power_usbregstatus_vbusdet_get(NRF_POWER)) {
        flags |= CORNIX_DIAG_FLAG_LEFT_VBUS;
    }

    uint16_t left_mv = 0;
    uint8_t left_pct = zmk_battery_state_of_charge();
#if DT_HAS_CHOSEN(zmk_battery)
    struct sensor_value v_val = {0};
    struct sensor_value soc_val = {0};
    if (device_is_ready(battery_dev) &&
        sensor_channel_get(battery_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &v_val) == 0) {
        left_mv = (uint16_t)CLAMP(v_val.val1 * 1000 + v_val.val2 / 1000, 0, UINT16_MAX);
        if (left_mv > 0 &&
            sensor_channel_get(battery_dev, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE, &soc_val) == 0) {
            left_pct = (uint8_t)CLAMP(soc_val.val1, 0, 100);
            flags |= CORNIX_DIAG_FLAG_LEFT_BATT_VALID;
        }
    }
#endif
    rep->left_pct = left_pct;
    rep->left_mv = sys_cpu_to_le16(left_mv);
    rep->left_uptime_s = sys_cpu_to_le32((uint32_t)(now_ms / 1000));
    rep->left_fw_hash = sys_cpu_to_le32(cornix_fw_git_hash);
    strncpy(rep->left_fw_rev, cornix_fw_rev_str(), sizeof(rep->left_fw_rev) - 1);

    uint8_t left_hdr[4];
    if (cornix_crash_log_read(left_hdr, sizeof(left_hdr)) >= 4) {
        uint16_t total = (uint16_t)left_hdr[2] | ((uint16_t)left_hdr[3] << 8);
        rep->left_crash_total = sys_cpu_to_le16(total);
    }

    struct cornix_split_link_telemetry split_tel;
    cornix_link_power_get_telemetry(&split_tel);
    if (split_tel.idle_mode) {
        flags |= CORNIX_DIAG_FLAG_IDLE_MODE;
    }
    if (split_tel.connected) {
        flags |= CORNIX_DIAG_FLAG_PEER_CONNECTED;
    }
    rep->split_tx_pwr_dbm = split_tel.tx_power_dbm;
    rep->split_rssi_dbm = split_tel.rssi_dbm;
    rep->split_interval = sys_cpu_to_le16(split_tel.interval_units);
    rep->split_latency = sys_cpu_to_le16(split_tel.latency);
    rep->split_timeout = sys_cpu_to_le16(split_tel.timeout_10ms);
    rep->split_disconnects = sys_cpu_to_le16(split_tel.disconnect_count);
    rep->split_soft_kicks = sys_cpu_to_le16(cornix_indicator_split_soft_kicks());
    rep->host_soft_kicks = sys_cpu_to_le16(cornix_indicator_host_soft_kicks());
    rep->peer_svc_missing = atomic_get(&peer_svc_missing) ? 1U : 0U;

    rep->host_profile = (uint8_t)zmk_ble_active_profile_index();
    rep->host_rssi_dbm = -127;
    if (host_conn != NULL) {
        struct bt_conn_info hinfo;
        if (bt_conn_get_info(host_conn, &hinfo) == 0) {
            rep->host_interval = sys_cpu_to_le16(hinfo.le.interval);
            rep->host_latency = sys_cpu_to_le16(hinfo.le.latency);
        }
        uint16_t hhandle = 0;
        int8_t hrssi = -127;
        if (bt_hci_get_conn_handle(host_conn, &hhandle) == 0 &&
            cornix_ll_peek_conn_rssi(hhandle, &hrssi)) {
            rep->host_rssi_dbm = hrssi;
        }
    }

    k_mutex_lock(&peer_cache_mutex, K_FOREVER);
    bool seen = cached_peer_seen;
    int64_t sync_ms = cached_peer_sync_ms;
    struct cornix_peer_diag_packet peer = cached_peer;
    k_mutex_unlock(&peer_cache_mutex);

    if (seen) {
        flags |= CORNIX_DIAG_FLAG_PEER_EVER_SEEN;
        if (peer.flags & CORNIX_PEER_FLAG_VBUS) {
            flags |= CORNIX_DIAG_FLAG_RIGHT_VBUS;
        }
        if (peer.flags & CORNIX_PEER_FLAG_BATT_VALID) {
            flags |= CORNIX_DIAG_FLAG_RIGHT_BATT_VALID;
        }
        rep->right_pct = peer.battery_pct;
        rep->right_mv = peer.battery_mv;
        rep->right_uptime_s = peer.uptime_s;
        uint32_t age_s = (now_ms > sync_ms) ? (uint32_t)((now_ms - sync_ms) / 1000) : 0U;
        rep->right_age_s = sys_cpu_to_le32(age_s);
        rep->right_fw_hash = peer.fw_hash;
        memcpy(rep->right_fw_rev, peer.fw_rev, sizeof(rep->right_fw_rev));
        rep->right_fw_rev[sizeof(rep->right_fw_rev) - 1] = '\0';
        rep->right_crash_total = peer.crash_total;
        uint8_t rcount = MIN(peer.crash_count, CORNIX_PEER_CRASH_MAX);
        rep->right_crash_count = rcount;
        if (rcount > 0) {
            memcpy(rep->right_crashes, peer.crashes, rcount * sizeof(struct cornix_crash_record));
        }
    }

    rep->flags = flags;

    /* Trigger an asynchronous refresh for subsequent reads when peer data is stale. */
    if (split_tel.connected && !atomic_get(&peer_svc_missing) &&
        (!seen || now_ms - sync_ms >= PEER_DIAG_MIN_ONDEMAND_GAP_MS)) {
        schedule_peer_fetch(K_MSEC(50));
    }

    return offsetof(struct cornix_host_diag_report, right_crashes) +
           rep->right_crash_count * sizeof(struct cornix_crash_record);
}

static ssize_t read_host_diag(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                              uint16_t len, uint16_t offset) {
    static struct cornix_host_diag_report snap;
    static size_t snap_len;

    if (offset == 0 || snap_len == 0) {
        snap_len = build_host_diag_report(conn, &snap);
    }

    return bt_gatt_attr_read(conn, attr, buf, len, offset, &snap, snap_len);
}

BT_GATT_SERVICE_DEFINE(cornix_crash_svc,
                       BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(CORNIX_CRASH_SERVICE_UUID)),
                       BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(CORNIX_CRASH_LOG_CHAR_UUID),
                                              BT_GATT_CHRC_READ, BT_GATT_PERM_READ_ENCRYPT,
                                              read_crash_log, NULL, NULL),
                       BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(CORNIX_DIAG_CHAR_UUID),
                                              BT_GATT_CHRC_READ, BT_GATT_PERM_READ_ENCRYPT,
                                              read_host_diag, NULL, NULL));
