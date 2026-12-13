/*
 * Read-only GATT characteristic on peripheral halves (cornix_right /
 * cornix_ph_left) exposing filtered battery millivolts, VBUS state, uptime,
 * firmware git revision/hash, and the newest crash-log records to the central
 * half for `cornix-battery --diag`.
 *
 * SPDX-License-Identifier: MIT
 */

#include <string.h>

#include <hal/nrf_power.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/byteorder.h>

#include <zmk/battery.h>

#include "cornix_diag.h"

BUILD_ASSERT(sizeof(struct cornix_peer_diag_packet) <= BT_ATT_MAX_ATTRIBUTE_LEN,
             "peer diag GATT payload exceeds ATT max attribute length");

#if DT_HAS_CHOSEN(zmk_battery)
static const struct device *const battery_dev = DEVICE_DT_GET(DT_CHOSEN(zmk_battery));
#endif

static size_t build_peer_diag_snapshot(struct cornix_peer_diag_packet *pkt) {
    memset(pkt, 0, sizeof(*pkt));
    pkt->version = CORNIX_DIAG_VERSION;

    if (nrf_power_usbregstatus_vbusdet_get(NRF_POWER)) {
        pkt->flags |= CORNIX_PEER_FLAG_VBUS;
    }

    uint16_t mv = 0;
    uint8_t pct = zmk_battery_state_of_charge();
#if DT_HAS_CHOSEN(zmk_battery)
    struct sensor_value v_val = {0};
    struct sensor_value soc_val = {0};
    if (device_is_ready(battery_dev) &&
        sensor_channel_get(battery_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &v_val) == 0) {
        mv = (uint16_t)CLAMP(v_val.val1 * 1000 + v_val.val2 / 1000, 0, UINT16_MAX);
        if (mv > 0 &&
            sensor_channel_get(battery_dev, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE, &soc_val) == 0) {
            pct = (uint8_t)CLAMP(soc_val.val1, 0, 100);
            pkt->flags |= CORNIX_PEER_FLAG_BATT_VALID;
        }
    }
#endif
    pkt->battery_pct = pct;
    pkt->battery_mv = sys_cpu_to_le16(mv);
    pkt->uptime_s = sys_cpu_to_le32((uint32_t)(k_uptime_get() / 1000));
    pkt->fw_hash = sys_cpu_to_le32(cornix_fw_git_hash);
    strncpy(pkt->fw_rev, cornix_fw_rev_str(), sizeof(pkt->fw_rev) - 1);

    uint8_t crash_buf[4 + CORNIX_PEER_CRASH_MAX * sizeof(struct cornix_crash_record)];
    size_t crash_bytes = cornix_crash_log_read(crash_buf, sizeof(crash_buf));
    if (crash_bytes >= 4) {
        uint16_t total = (uint16_t)crash_buf[2] | ((uint16_t)crash_buf[3] << 8);
        uint8_t count =
            (uint8_t)MIN((crash_bytes - 4) / sizeof(struct cornix_crash_record),
                         CORNIX_PEER_CRASH_MAX);
        pkt->crash_total = sys_cpu_to_le16(total);
        pkt->crash_count = count;
        if (count > 0) {
            memcpy(pkt->crashes, crash_buf + 4, count * sizeof(struct cornix_crash_record));
        }
    }

    return offsetof(struct cornix_peer_diag_packet, crashes) +
           pkt->crash_count * sizeof(struct cornix_crash_record);
}

static ssize_t read_peer_diag(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                              uint16_t len, uint16_t offset) {
    /* Rebuild only on offset == 0 so multi-chunk long reads see one coherent
     * snapshot; only the BT RX thread invokes GATT read callbacks.
     */
    static struct cornix_peer_diag_packet snap;
    static size_t snap_len;

    if (offset == 0 || snap_len == 0) {
        snap_len = build_peer_diag_snapshot(&snap);
    }

    return bt_gatt_attr_read(conn, attr, buf, len, offset, &snap, snap_len);
}

BT_GATT_SERVICE_DEFINE(
    cornix_peer_diag_svc,
    BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(CORNIX_PEER_DIAG_SERVICE_UUID)),
    BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(CORNIX_PEER_DIAG_CHAR_UUID), BT_GATT_CHRC_READ,
                           BT_GATT_PERM_READ_ENCRYPT, read_peer_diag, NULL, NULL));
