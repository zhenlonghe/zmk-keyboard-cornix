/*
 * Direct Link-Layer connection health sampler for Zephyr `ll_sw_split`.
 *
 * Kept in its own translation unit so internal controller headers (`lll.h`,
 * `ull_conn_types.h`) never collide with Bluetooth Host / ZMK headers.
 *
 * SPDX-License-Identifier: MIT
 */

#include "cornix_ll_health.h"

#include <zephyr/bluetooth/hci_types.h>
#include <zephyr/kernel.h>
#include <zephyr/sys/util.h>

#if IS_ENABLED(CONFIG_BT_LL_SW_SPLIT) && IS_ENABLED(CONFIG_BT_CTLR_CONN_RSSI)
#include <soc.h>

#include "hal/ccm.h"
#include "hal/cpu.h"
#include "hal/radio.h"

#include "util/dbuf.h"
#include "util/mem.h"
#include "util/memq.h"
#include "util/util.h"

#include "pdu_df.h"
#include "lll/pdu_vendor.h"
#include "pdu.h"

#include "lll.h"
#include "lll/lll_df_types.h"
#include "lll_conn.h"

#include "ll_sw/ull_tx_queue.h"
#include "ull_conn_types.h"
#include "ull_conn_internal.h"

bool cornix_ll_sample_conn_health(uint16_t handle, struct cornix_ll_conn_health *out) {
    unsigned int key = irq_lock();
    struct ll_conn *conn = ll_connected_get(handle);
    if (!conn) {
        irq_unlock(key);
        return false;
    }

    /* Hardware-atomic byte exchange (LDREXB/STREXB on Cortex-M4), safe even
     * against Zero-Latency RADIO_IRQn: consumes the latest received RSSI so a
     * subsequent blackout window returns BT_HCI_LE_RSSI_NOT_AVAILABLE instead
     * of a frozen pre-blackout reading.
     */
    uint8_t raw_rssi = __atomic_exchange_n(&conn->lll.rssi_latest, BT_HCI_LE_RSSI_NOT_AVAILABLE,
                                           __ATOMIC_ACQ_REL);
    uint16_t supv_expire = conn->supervision_expire;
    uint16_t supv_timeout = conn->supervision_timeout;
    uint16_t interval = conn->lll.interval;
    uint16_t latency = conn->lll.latency;
    irq_unlock(key);

    uint16_t missed_events = 0U;
    if (supv_expire > 0U && interval >= BT_HCI_LE_INTERVAL_MIN) {
        uint32_t interval_us = (uint32_t)interval * CONN_INT_UNIT_US;
        uint16_t reload =
            (uint16_t)DIV_ROUND_UP((uint32_t)supv_timeout * 10U * USEC_PER_MSEC, interval_us);
        missed_events = (reload > supv_expire) ? (reload - supv_expire) : 1U;
    }

    out->has_fresh_rssi = (raw_rssi != BT_HCI_LE_RSSI_NOT_AVAILABLE);
    if (out->has_fresh_rssi) {
        uint8_t mag = (raw_rssi > 126U) ? 126U : raw_rssi;
        out->rssi = -(int8_t)mag;
    } else {
        out->rssi = -127;
    }

    /* Two or more consecutive missed mandatory sync hops beyond slave latency
     * (87.5 ms in IDLE lat 0, 55 ms in ACTIVE lat 2) flags an ongoing stall
     * even if an earlier packet arrived near the start of the poll window.
     */
    out->link_stalled = (missed_events >= (uint16_t)(latency + 2U));
    return true;
}

bool cornix_ll_peek_conn_rssi(uint16_t handle, int8_t *out_rssi) {
    unsigned int key = irq_lock();
    struct ll_conn *conn = ll_connected_get(handle);
    if (!conn) {
        irq_unlock(key);
        return false;
    }
    uint8_t raw_rssi = conn->lll.rssi_latest;
    irq_unlock(key);

    if (raw_rssi == BT_HCI_LE_RSSI_NOT_AVAILABLE) {
        *out_rssi = -127;
    } else {
        uint8_t mag = (raw_rssi > 126U) ? 126U : raw_rssi;
        *out_rssi = -(int8_t)mag;
    }
    return true;
}
#else
bool cornix_ll_sample_conn_health(uint16_t handle, struct cornix_ll_conn_health *out) {
    ARG_UNUSED(handle);
    ARG_UNUSED(out);
    return false;
}

bool cornix_ll_peek_conn_rssi(uint16_t handle, int8_t *out_rssi) {
    ARG_UNUSED(handle);
    ARG_UNUSED(out_rssi);
    return false;
}
#endif
