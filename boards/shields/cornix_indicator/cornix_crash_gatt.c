/*
 * Read-only GATT service exposing the central half's crash log
 * (cornix_recovery.c) to the host: tools/cornix-battery.swift --crashes.
 *
 * Central (cornix_left) only — it is the half the host connects to. The
 * peripheral halves record crashes into their own flash page too, but no host
 * can reach them over BLE.
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>

#include "cornix_recovery.h"

/* Keep in sync with tools/cornix-battery.swift. */
#define CORNIX_CRASH_SERVICE_UUID                                                                  \
    BT_UUID_128_ENCODE(0x7f70c18a, 0x56c4, 0x4bae, 0x85e2, 0x124b362aea0d)
#define CORNIX_CRASH_LOG_CHAR_UUID                                                                 \
    BT_UUID_128_ENCODE(0xf914c67c, 0xbbb0, 0x4248, 0xb3a2, 0x83f4452c9f8f)

/* Header + the newest 15 records (484 B); the host reads it with a long read.
 * 16 would be 516 B, over the ATT spec's 512 B attribute-value limit: Zephyr
 * serves it anyway, but CoreBluetooth stops at 512 and the tool would decode
 * a truncated last record. */
#define CRASH_LOG_READ_RECORDS 15

BUILD_ASSERT(4 + CRASH_LOG_READ_RECORDS * sizeof(struct cornix_crash_record) <=
                 BT_ATT_MAX_ATTRIBUTE_LEN,
             "crash log GATT payload exceeds the ATT max attribute length");

static ssize_t read_crash_log(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
                              uint16_t len, uint16_t offset) {
    /* Rebuilt per (long-read) chunk; the log only changes at boot and in the
     * fatal handler, so consecutive chunks see the same bytes. Only the BT RX
     * thread calls this, so a static buffer is safe. */
    static uint8_t out[4 + CRASH_LOG_READ_RECORDS * sizeof(struct cornix_crash_record)];
    size_t n = cornix_crash_log_read(out, sizeof(out));

    return bt_gatt_attr_read(conn, attr, buf, len, offset, out, n);
}

BT_GATT_SERVICE_DEFINE(cornix_crash_svc,
                       BT_GATT_PRIMARY_SERVICE(BT_UUID_DECLARE_128(CORNIX_CRASH_SERVICE_UUID)),
                       BT_GATT_CHARACTERISTIC(BT_UUID_DECLARE_128(CORNIX_CRASH_LOG_CHAR_UUID),
                                              BT_GATT_CHRC_READ, BT_GATT_PERM_READ_ENCRYPT,
                                              read_crash_log, NULL, NULL));
