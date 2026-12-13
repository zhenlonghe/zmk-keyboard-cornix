#ifndef CORNIX_LL_HEALTH_H
#define CORNIX_LL_HEALTH_H

#include <stdbool.h>
#include <stdint.h>

struct cornix_ll_conn_health {
    int8_t rssi;
    bool has_fresh_rssi;
    bool link_stalled;
};

/*
 * Atomically sample and consume per-connection RSSI + supervision miss state
 * directly from Zephyr's in-MCU BLE Link Layer (`ll_sw_split`).
 *
 * Why `BT_HCI_OP_READ_RSSI` alone is unsafe for dynamic TX power:
 *   Zephyr's `lll_conn_isr_rx` only writes `conn->lll.rssi_latest` when a
 *   packet is received (`rssi_ready`), and `ll_rssi_get()` never clears it.
 *   During a sudden total signal blackout at -4 dBm, the peripheral stops
 *   hearing the central and sends no reply, leaving `rssi_latest` frozen at
 *   the last strong reading until supervision timeout disconnects the link.
 *
 * Consuming `rssi_latest` (swapping in `BT_HCI_LE_RSSI_NOT_AVAILABLE`) and
 * inspecting `conn->supervision_expire` detects silent packet blackouts and
 * consecutive missed mandatory sync events within a single 250 ms check.
 */
bool cornix_ll_sample_conn_health(uint16_t handle, struct cornix_ll_conn_health *out);

/* Non-destructive RSSI peek for host-link diagnostics (`cornix-battery --diag`). */
bool cornix_ll_peek_conn_rssi(uint16_t handle, int8_t *out_rssi);

#endif
