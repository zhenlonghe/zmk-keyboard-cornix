#ifndef CORNIX_DIAG_H
#define CORNIX_DIAG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <zephyr/sys/util.h>
#include <zephyr/toolchain.h>

#include "cornix_recovery.h"

/* Keep UUIDs and packed struct offsets in sync with tools/cornix-battery.swift. */
#define CORNIX_CRASH_SERVICE_UUID                                                                  \
    BT_UUID_128_ENCODE(0x7f70c18a, 0x56c4, 0x4bae, 0x85e2, 0x124b362aea0d)
#define CORNIX_CRASH_LOG_CHAR_UUID                                                                 \
    BT_UUID_128_ENCODE(0xf914c67c, 0xbbb0, 0x4248, 0xb3a2, 0x83f4452c9f8f)
#define CORNIX_DIAG_CHAR_UUID                                                                      \
    BT_UUID_128_ENCODE(0x52c81b21, 0x4f1e, 0x47d5, 0x9b64, 0x2c9d18e7a301)

#define CORNIX_PEER_DIAG_SERVICE_UUID                                                              \
    BT_UUID_128_ENCODE(0x8e41c290, 0x3b7a, 0x4c96, 0xa812, 0x6f0b9d34e510)
#define CORNIX_PEER_DIAG_CHAR_UUID                                                                 \
    BT_UUID_128_ENCODE(0x1b9a7f34, 0x61c8, 0x4e02, 0x93d5, 0xa45e20c78b11)

#define CORNIX_DIAG_VERSION 1U
#define CORNIX_DIAG_FW_STR_LEN 40U
#define CORNIX_PEER_CRASH_MAX 6U

#define CORNIX_PEER_FLAG_VBUS (1U << 0)
#define CORNIX_PEER_FLAG_BATT_VALID (1U << 1)

struct cornix_peer_diag_packet {
    uint8_t version;
    uint8_t flags;
    uint8_t battery_pct;
    uint8_t crash_count;
    uint16_t battery_mv;
    uint16_t crash_total;
    uint32_t uptime_s;
    uint32_t fw_hash;
    char fw_rev[CORNIX_DIAG_FW_STR_LEN];
    struct cornix_crash_record crashes[CORNIX_PEER_CRASH_MAX];
} __packed;

BUILD_ASSERT(offsetof(struct cornix_peer_diag_packet, crashes) == 56,
             "cornix_peer_diag_packet header offset drifted");

#define CORNIX_DIAG_FLAG_USB_HID_READY (1U << 0)
#define CORNIX_DIAG_FLAG_LEFT_VBUS (1U << 1)
#define CORNIX_DIAG_FLAG_LEFT_BATT_VALID (1U << 2)
#define CORNIX_DIAG_FLAG_IDLE_MODE (1U << 3)
#define CORNIX_DIAG_FLAG_PEER_CONNECTED (1U << 4)
#define CORNIX_DIAG_FLAG_PEER_EVER_SEEN (1U << 5)
#define CORNIX_DIAG_FLAG_RIGHT_VBUS (1U << 6)
#define CORNIX_DIAG_FLAG_RIGHT_BATT_VALID (1U << 7)

struct cornix_host_diag_report {
    uint8_t version;
    uint8_t flags;
    uint8_t left_pct;
    uint8_t right_pct;
    uint16_t left_mv;
    uint16_t right_mv;
    uint32_t left_uptime_s;
    uint32_t right_uptime_s;
    uint32_t right_age_s;
    uint32_t left_fw_hash;
    uint32_t right_fw_hash;
    char left_fw_rev[CORNIX_DIAG_FW_STR_LEN];
    char right_fw_rev[CORNIX_DIAG_FW_STR_LEN];
    int8_t split_tx_pwr_dbm;
    int8_t split_rssi_dbm;
    uint8_t host_profile;
    int8_t host_rssi_dbm;
    uint16_t split_interval;
    uint16_t split_latency;
    uint16_t split_timeout;
    uint16_t split_disconnects;
    uint16_t split_soft_kicks;
    uint16_t host_soft_kicks;
    uint16_t host_interval;
    uint16_t host_latency;
    uint16_t left_crash_total;
    uint16_t right_crash_total;
    uint8_t right_crash_count;
    uint8_t peer_svc_missing;
    uint16_t reserved;
    struct cornix_crash_record right_crashes[CORNIX_PEER_CRASH_MAX];
} __packed;

BUILD_ASSERT(offsetof(struct cornix_host_diag_report, right_crashes) == 136,
             "cornix_host_diag_report header offset drifted");
BUILD_ASSERT(sizeof(struct cornix_host_diag_report) == 328,
             "cornix_host_diag_report size drifted");

struct cornix_split_link_telemetry {
    bool connected;
    bool idle_mode;
    int8_t tx_power_dbm;
    int8_t rssi_dbm;
    uint16_t interval_units;
    uint16_t latency;
    uint16_t timeout_10ms;
    uint16_t disconnect_count;
};

extern const uint32_t cornix_fw_git_hash;
const char *cornix_fw_rev_str(void);
void cornix_link_power_get_telemetry(struct cornix_split_link_telemetry *out);
uint16_t cornix_indicator_split_soft_kicks(void);
uint16_t cornix_indicator_host_soft_kicks(void);

#endif
