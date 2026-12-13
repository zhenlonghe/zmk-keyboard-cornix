#ifndef CORNIX_TX_POWER_POLICY_H
#define CORNIX_TX_POWER_POLICY_H

#include <stdbool.h>
#include <stdint.h>

/*
 * Split-link-only dynamic TX power ladder (cornix_left central -> cornix_right).
 *
 * Restricted strictly to the split link (BT_CONN_ROLE_CENTRAL): cornix_right
 * uses identical E73 hardware locked at a known +8 dBm, making path loss
 * symmetric and calibrated. Host links (unknown peer TX power), advertising,
 * scanning, and fresh connections stay fixed at +8 dBm.
 *
 * Fast-guard + slow step-down asymmetric control:
 *   - While TX power is reduced (< +8 dBm), the driver samples controller link
 *     health every 200 ms (10x faster than the 2 s split supervision timeout),
 *     atomically consuming `rssi_latest` and checking `supervision_expire`.
 *   - If packets stop arriving (`link_stalled` or `!has_fresh_rssi` while
 *     below +8 dBm), TX power blasts immediately back to +8 dBm instead of
 *     trusting a stale controller RSSI reading.
 *   - Weak fresh RSSI also steps up immediately in 1 sample (<= 200 ms).
 *   - Step-down advances `strong_streak` only on the 5 s slow cadence
 *     (`allow_step_down == true`), requiring 3 x 5 s = 15 s of uninterrupted
 *     strong packets and taking the worst RSSI seen across all 200 ms checks.
 */
#define CORNIX_TX_PWR_DEFAULT_DBM 8
#define CORNIX_TX_PWR_DOWN_SAMPLES 3

/* nRF52840 RSSISAMPLE produces -126..0 dBm; 0x7F (-127) is NOT_AVAILABLE and
 * +127 is HCI error. Readings above -10 dBm are bogus/saturated.
 */
#define CORNIX_RSSI_MIN_VALID (-126)
#define CORNIX_RSSI_MAX_VALID (-10)

struct cornix_tx_power_state {
    int8_t current_dbm;
    int8_t worst_down_dbm;
    uint8_t strong_streak;
};

struct cornix_tx_power_sample {
    int8_t rssi;
    bool has_fresh_rssi;
    bool link_stalled;
    bool allow_step_down;
};

static inline void cornix_tx_power_reset(struct cornix_tx_power_state *st) {
    st->current_dbm = CORNIX_TX_PWR_DEFAULT_DBM;
    st->worst_down_dbm = CORNIX_TX_PWR_DEFAULT_DBM;
    st->strong_streak = 0;
}

static inline int8_t cornix_tx_power_down_target(int8_t rssi) {
    if (rssi >= -50) {
        return -4;
    }
    if (rssi >= -60) {
        return 0;
    }
    if (rssi >= -68) {
        return 4;
    }
    return 8;
}

static inline int8_t cornix_tx_power_up_target(int8_t cur_dbm, int8_t rssi) {
    if (cur_dbm <= -4 && rssi < -56) {
        if (rssi < -74) {
            return 8;
        }
        if (rssi < -66) {
            return 4;
        }
        return 0;
    }
    if (cur_dbm <= 0 && rssi < -66) {
        return (rssi < -74) ? 8 : 4;
    }
    if (cur_dbm <= 4 && rssi < -74) {
        return 8;
    }
    return cur_dbm;
}

static inline bool cornix_tx_power_update(struct cornix_tx_power_state *st,
                                          const struct cornix_tx_power_sample *sample,
                                          int8_t *out_dbm) {
    /* Packet blackout or missed mandatory sync events: never trust a frozen
     * controller RSSI; restore full +8 dBm immediately.
     */
    if (sample->link_stalled ||
        (!sample->has_fresh_rssi && st->current_dbm < CORNIX_TX_PWR_DEFAULT_DBM)) {
        st->strong_streak = 0;
        if (st->current_dbm < CORNIX_TX_PWR_DEFAULT_DBM) {
            st->current_dbm = CORNIX_TX_PWR_DEFAULT_DBM;
            *out_dbm = CORNIX_TX_PWR_DEFAULT_DBM;
            return true;
        }
        return false;
    }

    if (!sample->has_fresh_rssi || sample->rssi < CORNIX_RSSI_MIN_VALID ||
        sample->rssi > CORNIX_RSSI_MAX_VALID) {
        st->strong_streak = 0;
        return false;
    }

    int8_t up_dbm = cornix_tx_power_up_target(st->current_dbm, sample->rssi);
    if (up_dbm > st->current_dbm) {
        st->current_dbm = up_dbm;
        st->strong_streak = 0;
        *out_dbm = up_dbm;
        return true;
    }

    int8_t down_dbm = cornix_tx_power_down_target(sample->rssi);
    if (down_dbm >= st->current_dbm) {
        st->strong_streak = 0;
        return false;
    }

    /* Track the worst (highest-power) tier across both 200 ms fast-guard checks
     * and 5 s step-down epochs so brief dips between 5 s ticks are respected.
     */
    if (st->strong_streak == 0 || down_dbm > st->worst_down_dbm) {
        st->worst_down_dbm = down_dbm;
    }

    if (!sample->allow_step_down) {
        return false;
    }

    st->strong_streak++;
    if (st->strong_streak >= CORNIX_TX_PWR_DOWN_SAMPLES) {
        st->current_dbm = st->worst_down_dbm;
        st->strong_streak = 0;
        *out_dbm = st->current_dbm;
        return true;
    }
    return false;
}

#endif
