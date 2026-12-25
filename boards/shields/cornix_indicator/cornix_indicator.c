/*
 * Cornix two-LED status indicator.
 * Ported from the RMK implementation in rmk-cornix/src/ws2812.rs.
 *
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include <stdint.h>

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/led_strip.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/sys/atomic.h>
#include <zephyr/sys/reboot.h>

#include <hal/nrf_power.h>
#if !IS_ENABLED(CONFIG_USB_DEVICE_STACK) && IS_ENABLED(CONFIG_NRFX_POWER)
#include <nrfx_power.h>
#include <zephyr/dt-bindings/regulator/nrf5x.h>
#endif

#include <zmk/activity.h>
#include <zmk/ble.h>
#include <zmk/battery.h>
#include <zmk/endpoints.h>
#include <zmk/event_manager.h>
#include <zmk/events/activity_state_changed.h>
#include <zmk/events/battery_state_changed.h>
#include <zmk/events/ble_active_profile_changed.h>
#include <zmk/events/position_state_changed.h>
#include <zmk/events/split_peripheral_status_changed.h>
#include <zmk/workqueue.h>

#include "../../jzf/cornix/battery_curve.h"
#include "cornix_recovery.h"
#include "reconnect_policy.h"
#include "split_params_policy.h"

#if IS_ENABLED(CONFIG_ZMK_USB)
#include <zmk/events/usb_conn_state_changed.h>
#include <zmk/usb.h>
#endif

#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
#include <dt-bindings/zmk/hid_indicators.h>
#include <zmk/events/hid_indicators_changed.h>
#endif

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/hci_types.h>
#include <zmk/split/transport/central.h>
#else
#include <zephyr/bluetooth/conn.h>
#include <zmk/split/bluetooth/peripheral.h>
#endif

LOG_MODULE_REGISTER(cornix_indicator, CONFIG_ZMK_LOG_LEVEL);

#define LED_STRIP_NODE DT_ALIAS(status_ws2812)
#define LED_POWER_NODE DT_ALIAS(status_led_power)

#define ANIM_INTERVAL_MS 33
#if IS_ENABLED(CONFIG_USB_DEVICE_STACK) || IS_ENABLED(CONFIG_NRFX_POWER)
/* Halves with a USB stack get zmk_usb_conn_state_changed, and halves without
 * one arm NRF_POWER's hardware USBDETECTED/USBREMOVED interrupt below, so idle
 * wakeups only need to feed the 30 s hardware watchdog every 5 s.
 */
#define IDLE_INTERVAL_MS 5000
#else
#define IDLE_INTERVAL_MS 1000
#endif
#define NOTICE_MS 3000
#define ACTIVITY_MS 60000
#define LOW_ALERT_MS 5000
#define LOW_QUIET_MS (5 * 60 * 1000)
#define BREATH_STEPS 64
#define BREATH_PERIOD_MS 3000
#define LOW_BLINK_PERIOD_MS 1200
/* Link-established acknowledgement: two soft gamma pulses, then off. Short
 * enough not to linger, distinct from the slow advertising breath. */
#define CONNECT_PULSE_MS 360
#define CONNECT_GAP_MS 140
#define CONNECT_FLASH_MS (2 * CONNECT_PULSE_MS + CONNECT_GAP_MS)
#define FADE_STEP 3
#define BATTERY_LOW 20
#define BATTERY_FULL 95
/* ZMK stops its battery timer outside ACTIVE, so a half left on the charger
 * untouched would keep showing the plug-in level forever. Sample it here at
 * this period while VBUS is present and ZMK isn't sampling. */
#define CHARGE_SAMPLE_MS 60000
#define RECONNECT_RECOVERY_DELAY_MS 30000
#define RECONNECT_RECENT_ACTIVITY_MS 60000

struct color {
    uint8_t r;
    uint8_t g;
    uint8_t b;
};

enum effect_kind {
    EFFECT_OFF,
    EFFECT_SOLID,
    EFFECT_BREATH,
    EFFECT_LOW_BATTERY,
    EFFECT_CONNECT_FLASH,
};

struct effect {
    enum effect_kind kind;
    struct color color;
    int64_t since; /* EFFECT_CONNECT_FLASH: start of the pulse pattern */
};

struct indicator_state {
    bool initialized;
    bool pending;
    bool battery_known;
    uint8_t battery;
    bool charging;
    /* Charge-complete detector (battery_curve.h); valid while charging. */
    struct cornix_charge_detector charge;
    uint8_t ble_profile;
    bool ble_connected;
    bool ble_advertising;
    bool peer_connected;
    bool caps_lock;
    bool sleeping;

    int64_t ble_since;
    int64_t peer_since;
    int64_t charge_since;
    int64_t low_alert_until;
    int64_t low_next_alert;

    struct color cur_inner;
    struct color cur_outer;
    struct color tgt_inner;
    struct color tgt_outer;
    bool inner_active;
    bool outer_active;

    bool rail_on;
    bool last_valid;
    struct color last_inner;
    struct color last_outer;
};

static const struct color OFF = {0, 0, 0};
static const struct color GREEN = {.r = 0, .g = 18, .b = 0};
static const struct color BLUE = {.r = 0, .g = 0, .b = 18};
static const struct color CORAL = {.r = 18, .g = 8, .b = 5};
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static const struct color AMBER = {.r = 18, .g = 7, .b = 0};
/* Profile 0 (the default device) is sapphire so a normal wake shows only
 * blue-family pixels alongside the blue split-link LEDs. */
static const struct color PROFILE_COLORS[] = {
    {.r = 2, .g = 3, .b = 22},
    {.r = 3, .g = 14, .b = 5},
    {.r = 14, .g = 4, .b = 22},
    {.r = 20, .g = 2, .b = 4},
    {.r = 20, .g = 12, .b = 16},
};
#endif

static const struct device *const led_strip = DEVICE_DT_GET(LED_STRIP_NODE);
static const struct gpio_dt_spec led_power = GPIO_DT_SPEC_GET(LED_POWER_NODE, control_gpios);

static struct indicator_state state;
static atomic_t indicator_ready = ATOMIC_INIT(0);
K_MUTEX_DEFINE(state_mutex);
K_MUTEX_DEFINE(render_mutex);
static struct k_work_delayable indicator_work;

#if DT_HAS_CHOSEN(zmk_battery)
static const struct device *const battery_dev = DEVICE_DT_GET(DT_CHOSEN(zmk_battery));
static int64_t last_charge_sample = INT64_MIN / 2;
#endif

#if IS_ENABLED(CONFIG_ZMK_SLEEP) && !IS_ENABLED(CONFIG_USB_DEVICE_STACK)
/* ZMK's activity.c only suppresses deep sleep via is_usb_power_present() when
 * CONFIG_USB_DEVICE_STACK is enabled. On halves with CONFIG_ZMK_USB=n
 * (cornix_right / cornix_ph_left), keep ZMK awake while VBUS charging and the
 * full-charge notice haven't completed, then stop so a topped-up half can
 * still enter System OFF. Calling zmk_listener_activity.callback(NULL) resets
 * ZMK's idle timer locally without synthesizing key/sensor events. */
#define CHARGE_KEEPALIVE_MS MAX(60000, CONFIG_ZMK_IDLE_SLEEP_TIMEOUT / 2)
extern const struct zmk_listener zmk_listener_activity;
static int64_t last_charge_keepalive = INT64_MIN / 2;
#endif

/* The encoder A/B pins use GPIO SENSE (sense-edge-mask in cornix.dtsi), and
 * SENSE stays live in System OFF: turning the knob would wake the half from
 * soft off / deep sleep, and a detent resting with a contact closed would sink
 * current through the pull-up. The EC11 driver has no PM hooks, so the
 * indicator's PM device (suspended by zmk_pm_suspend_devices() on both paths)
 * disconnects the pins instead. */
#if DT_NODE_HAS_STATUS(DT_NODELABEL(left_encoder), okay)
#define ENCODER_NODE DT_NODELABEL(left_encoder)
#elif DT_NODE_HAS_STATUS(DT_NODELABEL(right_encoder), okay)
#define ENCODER_NODE DT_NODELABEL(right_encoder)
#endif

#ifdef ENCODER_NODE
static const struct gpio_dt_spec encoder_pins[] = {
    GPIO_DT_SPEC_GET(ENCODER_NODE, a_gpios),
    GPIO_DT_SPEC_GET(ENCODER_NODE, b_gpios),
};

static void encoder_pins_suspend(void) {
    for (size_t i = 0; i < ARRAY_SIZE(encoder_pins); i++) {
        gpio_pin_interrupt_configure_dt(&encoder_pins[i], GPIO_INT_DISABLE);
        gpio_pin_configure_dt(&encoder_pins[i], GPIO_DISCONNECTED);
    }
}

/* Only reached when zmk_pm_suspend_devices() fails and rolls back; a real wake
 * from System OFF is a reset and the EC11 driver re-inits the pins itself. */
static void encoder_pins_resume(void) {
    for (size_t i = 0; i < ARRAY_SIZE(encoder_pins); i++) {
        gpio_pin_configure_dt(&encoder_pins[i], GPIO_INPUT);
        gpio_pin_interrupt_configure_dt(&encoder_pins[i], GPIO_INT_EDGE_BOTH);
    }
}
#else
static void encoder_pins_suspend(void) {}
static void encoder_pins_resume(void) {}
#endif

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static struct cornix_reconnect_policy reconnect_policy;
static struct cornix_soft_heal_policy soft_heal_policy;
static struct k_work_delayable reconnect_recovery_work;
static struct k_work_delayable soft_heal_work;
static int64_t last_key_activity = -RECONNECT_RECENT_ACTIVITY_MS;
static atomic_t peer_conn_count = ATOMIC_INIT(0);
static atomic_t split_soft_kick_count = ATOMIC_INIT(0);
static atomic_t host_soft_kick_count = ATOMIC_INIT(0);
extern const struct zmk_split_transport_central bt_central;
extern struct k_work update_advertising_work;
#if IS_ENABLED(CONFIG_ZMK_USB)
/* Guarded by state_mutex; see the zmk_usb_conn_state_changed handler. */
static bool usb_hid_was_ready;
#endif
#endif

#if !IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#define ADV_RETRY_MS 30000
extern const struct zmk_listener zmk_listener_activity;
extern struct k_work advertising_work; /* ZMK's split/bluetooth/peripheral.c */
static int64_t last_adv_retry;

static void find_active_central_cb(struct bt_conn *conn, void *data) {
    struct bt_conn_info info;

    if (bt_conn_get_info(conn, &info) != 0 || info.state != BT_CONN_STATE_CONNECTED) {
        return;
    }
    if (cornix_split_params_central_active((struct cornix_split_params){
            .interval = info.le.interval, .latency = info.le.latency})) {
        *(bool *)data = true;
    }
}

/* ZMK's sleep timer only counts this half's own keys. After 20 min of typing on
 * the left half alone this one powered off, which lost the next right-hand key
 * and left the left half scanning for it at 50% duty; count the central's
 * activity too. Call without state_mutex held: activity_state_changed comes
 * back into indicator_listener.
 *
 * While unlinked, also resubmit advertising: ZMK never retries a failed
 * bt_le_adv_start(). It returns -EALREADY when advertising is already up. */
static void peripheral_link_upkeep(bool connected, int64_t now) {
    if (connected) {
        bool central_active = false;

        last_adv_retry = now;
        bt_conn_foreach(BT_CONN_TYPE_LE, find_active_central_cb, &central_active);
        if (central_active) {
            zmk_listener_activity.callback(NULL);
        }
    } else if (now - last_adv_retry >= ADV_RETRY_MS) {
        last_adv_retry = now;
        k_work_submit(&advertising_work);
    }
}
#endif

static bool color_equal(struct color a, struct color b) {
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

static bool elapsed_less_than(int64_t now, int64_t since, int64_t duration) {
    return now - since < duration;
}

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static struct color profile_color(uint8_t profile) {
    return PROFILE_COLORS[MIN(profile, ARRAY_SIZE(PROFILE_COLORS) - 1)];
}
#endif

static uint8_t breath_level(int64_t now) {
    uint32_t ms = now % BREATH_PERIOD_MS;
    uint32_t index = ms * BREATH_STEPS / BREATH_PERIOD_MS;
    uint32_t half = BREATH_STEPS / 2;
    uint32_t up = index < half ? index : BREATH_STEPS - index;
    uint32_t linear = up * 1000 / half;
    uint32_t gamma = linear * linear / 1000;

    return gamma * 255 / 1000;
}

static uint8_t connect_flash_level(int64_t now, int64_t since) {
    int64_t elapsed = now - since;

    if (elapsed < 0 || elapsed >= CONNECT_FLASH_MS) {
        return 0;
    }

    uint32_t t = (uint32_t)elapsed;
    if (t >= CONNECT_PULSE_MS) {
        if (t < CONNECT_PULSE_MS + CONNECT_GAP_MS) {
            return 0;
        }
        t -= CONNECT_PULSE_MS + CONNECT_GAP_MS;
    }

    uint32_t half = CONNECT_PULSE_MS / 2;
    uint32_t up = t < half ? t : CONNECT_PULSE_MS - t;
    uint32_t linear = up * 1000 / half;
    uint32_t gamma = linear * linear / 1000;

    return gamma * 255 / 1000;
}

static struct color scale_color(struct color color, uint8_t level) {
    return (struct color){
        .r = (uint16_t)color.r * level / 255,
        .g = (uint16_t)color.g * level / 255,
        .b = (uint16_t)color.b * level / 255,
    };
}

static bool low_blink_on(int64_t now) {
    uint32_t ms = now % LOW_BLINK_PERIOD_MS;
    return ms < 200 || (ms >= 400 && ms < 600);
}

static struct color effect_color(struct effect effect, int64_t now) {
    switch (effect.kind) {
    case EFFECT_SOLID:
        return effect.color;
    case EFFECT_BREATH:
        return scale_color(effect.color, breath_level(now));
    case EFFECT_LOW_BATTERY:
        return low_blink_on(now) ? CORAL : OFF;
    case EFFECT_CONNECT_FLASH:
        return scale_color(effect.color, connect_flash_level(now, effect.since));
    case EFFECT_OFF:
    default:
        return OFF;
    }
}

static bool effect_is_animated(struct effect effect) {
    return effect.kind == EFFECT_BREATH || effect.kind == EFFECT_LOW_BATTERY ||
           effect.kind == EFFECT_CONNECT_FLASH;
}

/* The pulse shape is drawn directly; FADE_STEP smoothing would flatten it. */
static bool effect_is_direct(struct effect effect) {
    return effect.kind == EFFECT_CONNECT_FLASH;
}

static bool battery_at_least(uint8_t threshold) {
    return state.battery_known && state.battery >= threshold;
}

static bool battery_at_most(uint8_t threshold) {
    return state.battery_known && state.battery <= threshold;
}

static void set_charging_locked(bool charging, int64_t now) {
    if (charging == state.charging) {
        return;
    }

    state.charging = charging;
    state.charge_since = now;
    /* state.battery still holds the last pre-plug (resting) reading here. */
    cornix_charge_start(&state.charge, charging && battery_at_least(BATTERY_FULL));
#if IS_ENABLED(CONFIG_ZMK_SLEEP) && !IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    if (charging) {
        last_charge_keepalive = INT64_MIN / 2;
    }
#endif
    state.pending = true;
}

static void set_battery_locked(uint8_t level) {
    bool changed = !state.battery_known || state.battery != level;

    state.battery_known = true;
    state.battery = level;

    if (changed) {
        state.pending = true;
    }
}

/* Full comes from the voltage plateau, not the SoC under charge current; see
 * cornix_charge_update() in battery_curve.h. */
static void update_charge_full_locked(uint16_t mv, int64_t now) {
    if (!state.charging || state.charge.full) {
        return;
    }
    if (cornix_charge_update(&state.charge, mv, now)) {
        state.charge_since = now;
        state.pending = true;
    }
}

static void set_peer_connected_locked(bool connected, int64_t now) {
    if (connected == state.peer_connected) {
        return;
    }

    state.peer_connected = connected;
    state.peer_since = now;
    state.pending = true;
}

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static void set_ble_state_locked(uint8_t profile, bool connected, int64_t now) {
    bool advertising = !connected;

    if (profile != state.ble_profile || connected != state.ble_connected ||
        advertising != state.ble_advertising) {
        state.ble_since = now;
        state.pending = true;
    }

    state.ble_profile = profile;
    state.ble_connected = connected;
    state.ble_advertising = advertising;
}

#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
static void set_caps_lock_locked(bool enabled) {
    if (enabled != state.caps_lock) {
        state.caps_lock = enabled;
        state.pending = true;
    }
}
#endif
#endif

static void set_sleeping_locked(bool sleeping) {
    if (sleeping != state.sleeping) {
        state.sleeping = sleeping;
        state.pending = true;
    }
}

static bool read_peer_connected(void) {
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    return atomic_get(&peer_conn_count) > 0;
#else
    return zmk_split_bt_peripheral_is_connected();
#endif
}

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
static bool usb_output_active(void) {
#if IS_ENABLED(CONFIG_ZMK_USB)
    return zmk_usb_is_hid_ready();
#else
    return false;
#endif
}

static bool reconnect_activity_is_recent(int64_t now) {
    return elapsed_less_than(now, last_key_activity, RECONNECT_RECENT_ACTIVITY_MS);
}

static void update_reconnect_recovery_locked(int64_t now) {
    if (!state.initialized) {
        return;
    }

    struct cornix_reconnect_inputs inputs = {
        .host_connected = state.ble_connected,
        .peer_connected = state.peer_connected,
        .usb_active = usb_output_active(),
        .deep_sleeping = state.sleeping,
        .recent_activity = reconnect_activity_is_recent(now),
    };
    enum cornix_reconnect_action action = cornix_reconnect_policy_update(&reconnect_policy, &inputs);

    if (action == CORNIX_RECONNECT_SCHEDULE) {
        k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &reconnect_recovery_work,
                                    K_MSEC(RECONNECT_RECOVERY_DELAY_MS));
    } else if (action == CORNIX_RECONNECT_CANCEL) {
        k_work_cancel_delayable(&reconnect_recovery_work);
    }

    uint32_t heal_delay_ms = cornix_soft_heal_delay_ms(&soft_heal_policy, &inputs);
    enum cornix_reconnect_action heal_action = cornix_soft_heal_update(&soft_heal_policy, &inputs);
    if (heal_action == CORNIX_RECONNECT_SCHEDULE) {
        k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &soft_heal_work,
                                    K_MSEC(heal_delay_ms));
    } else if (heal_action == CORNIX_RECONNECT_CANCEL) {
        k_work_cancel_delayable(&soft_heal_work);
    }
}

struct split_heal_scan_ctx {
    bool any_connected;
};

static void cancel_stuck_split_connecting(struct bt_conn *conn, void *data) {
    struct split_heal_scan_ctx *ctx = data;
    struct bt_conn_info info;

    if (bt_conn_get_info(conn, &info) != 0 || info.role != BT_CONN_ROLE_CENTRAL) {
        return;
    }
    if (info.state == BT_CONN_STATE_CONNECTED) {
        ctx->any_connected = true;
    } else if (info.state == BT_CONN_STATE_CONNECTING) {
        (void)bt_conn_disconnect(conn, BT_HCI_ERR_REMOTE_USER_TERM_CONN);
    }
}

static void soft_heal_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    k_mutex_lock(&state_mutex, K_FOREVER);
    int64_t now = k_uptime_get();
    set_peer_connected_locked(read_peer_connected(), now);
    set_ble_state_locked(zmk_ble_active_profile_index(), zmk_ble_active_profile_is_connected(),
                         now);
    struct cornix_reconnect_inputs inputs = {
        .host_connected = state.ble_connected,
        .peer_connected = state.peer_connected,
        .usb_active = usb_output_active(),
        .deep_sleeping = state.sleeping,
        .recent_activity = reconnect_activity_is_recent(now),
    };
    uint8_t host_attempt = 0;
    uint8_t targets = cornix_soft_heal_expired(&soft_heal_policy, &inputs, &host_attempt);
    update_reconnect_recovery_locked(now);
    k_mutex_unlock(&state_mutex);

    if (targets & CORNIX_SOFT_HEAL_TARGET_PEER) {
        struct split_heal_scan_ctx scan_ctx = {0};
        bt_conn_foreach(BT_CONN_TYPE_LE, cancel_stuck_split_connecting, &scan_ctx);
        if (!scan_ctx.any_connected && bt_central.api != NULL &&
            bt_central.api->set_enabled != NULL) {
            LOG_WRN("Soft-healing stuck split scan");
            (void)bt_central.api->set_enabled(false);
            (void)bt_central.api->set_enabled(true);
            atomic_inc(&split_soft_kick_count);
        }
    }

    if (targets & CORNIX_SOFT_HEAL_TARGET_HOST) {
        LOG_WRN("Soft-healing host advertising (attempt %u)", host_attempt);
        if (host_attempt >= 2U) {
            /* bt_set_name(bt_get_name()) short-circuits with 0 flash writes in
             * Zephyr when unchanged, while forcing ble.c to stop and restart
             * controller advertising if advertising_status drifted.
             */
            (void)zmk_ble_set_device_name((char *)bt_get_name());
        }
        k_work_submit(&update_advertising_work);
        atomic_inc(&host_soft_kick_count);
    }
}

uint16_t cornix_indicator_split_soft_kicks(void) {
    return (uint16_t)MIN(atomic_get(&split_soft_kick_count), UINT16_MAX);
}

uint16_t cornix_indicator_host_soft_kicks(void) {
    return (uint16_t)MIN(atomic_get(&host_soft_kick_count), UINT16_MAX);
}

static void reconnect_recovery_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    k_mutex_lock(&state_mutex, K_FOREVER);
    int64_t now = k_uptime_get();
    set_peer_connected_locked(read_peer_connected(), now);
    set_ble_state_locked(zmk_ble_active_profile_index(), zmk_ble_active_profile_is_connected(),
                         now);
    struct cornix_reconnect_inputs inputs = {
        .host_connected = state.ble_connected,
        .peer_connected = state.peer_connected,
        .usb_active = usb_output_active(),
        .deep_sleeping = state.sleeping,
        .recent_activity = reconnect_activity_is_recent(now),
    };
    bool should_reboot = cornix_reconnect_policy_expired(&reconnect_policy, &inputs);
    k_mutex_unlock(&state_mutex);

    if (should_reboot) {
        LOG_WRN("Both BLE links remained disconnected; rebooting for recovery");
        sys_reboot(SYS_REBOOT_COLD);
    }
}
#endif

static void refresh_low_battery_locked(int64_t now) {
    if (!battery_at_most(BATTERY_LOW)) {
        state.low_alert_until = now;
        state.low_next_alert = now;
        return;
    }

    if (now >= state.low_next_alert) {
        state.low_alert_until = now + LOW_ALERT_MS;
        state.low_next_alert = now + LOW_ALERT_MS + LOW_QUIET_MS;
    }
}

static bool low_blinking(int64_t now) {
    return battery_at_most(BATTERY_LOW) && now < state.low_alert_until;
}

static struct effect inner_effect(int64_t now) {
    if (state.charging) {
        if (state.charge.full) {
            return elapsed_less_than(now, state.charge_since, NOTICE_MS)
                       ? (struct effect){EFFECT_SOLID, GREEN}
                       : (struct effect){EFFECT_OFF, OFF};
        }
        return (struct effect){EFFECT_BREATH, GREEN};
    }

    if (low_blinking(now)) {
        return (struct effect){EFFECT_LOW_BATTERY, CORAL};
    }

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (!state.peer_connected) {
        return elapsed_less_than(now, state.peer_since, ACTIVITY_MS)
                   ? (struct effect){EFFECT_BREATH, BLUE}
                   : (struct effect){EFFECT_OFF, OFF};
    }
    if (elapsed_less_than(now, state.peer_since, CONNECT_FLASH_MS)) {
        return (struct effect){EFFECT_CONNECT_FLASH, BLUE, state.peer_since};
    }
#endif

    return (struct effect){EFFECT_OFF, OFF};
}

static struct effect outer_effect(int64_t now) {
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (state.ble_connected && elapsed_less_than(now, state.ble_since, CONNECT_FLASH_MS)) {
        return (struct effect){EFFECT_CONNECT_FLASH, profile_color(state.ble_profile),
                               state.ble_since};
    }
    if (state.ble_advertising && elapsed_less_than(now, state.ble_since, ACTIVITY_MS)) {
        return (struct effect){EFFECT_BREATH, profile_color(state.ble_profile)};
    }
    if (state.caps_lock) {
        return (struct effect){EFFECT_SOLID, AMBER};
    }
#else
    if (state.peer_connected) {
        return elapsed_less_than(now, state.peer_since, CONNECT_FLASH_MS)
                   ? (struct effect){EFFECT_CONNECT_FLASH, BLUE, state.peer_since}
                   : (struct effect){EFFECT_OFF, OFF};
    }
    if (elapsed_less_than(now, state.peer_since, ACTIVITY_MS)) {
        return (struct effect){EFFECT_BREATH, BLUE};
    }
#endif

    return (struct effect){EFFECT_OFF, OFF};
}

static uint8_t approach_channel(uint8_t current, uint8_t target) {
    if (current < target) {
        return MIN(current + FADE_STEP, target);
    }
    if (current > target) {
        return MAX(current - MIN(current, FADE_STEP), target);
    }
    return current;
}

static struct color approach(struct color current, struct color target) {
    return (struct color){
        .r = approach_channel(current.r, target.r),
        .g = approach_channel(current.g, target.g),
        .b = approach_channel(current.b, target.b),
    };
}

static bool is_animating_locked(void) {
    return state.inner_active || state.outer_active ||
           !color_equal(state.cur_inner, state.tgt_inner) ||
           !color_equal(state.cur_outer, state.tgt_outer);
}

static int render(struct color inner, struct color outer) {
    int rc = 0;

    k_mutex_lock(&render_mutex, K_FOREVER);
    k_mutex_lock(&state_mutex, K_FOREVER);
    if (state.sleeping) {
        inner = OFF;
        outer = OFF;
    }
    k_mutex_unlock(&state_mutex);

    bool any_on = !color_equal(inner, OFF) || !color_equal(outer, OFF);

    if (!any_on && !state.rail_on) {
        state.last_valid = false;
        goto out;
    }

    if (any_on && !state.rail_on) {
        rc = gpio_pin_set_dt(&led_power, 1);
        if (rc < 0) {
            LOG_ERR("Failed to enable LED power: %d", rc);
            goto out;
        }
        k_msleep(5);
        state.rail_on = true;
        state.last_valid = false;
    }

    if (!state.last_valid || !color_equal(inner, state.last_inner) ||
        !color_equal(outer, state.last_outer)) {
        struct led_rgb pixels[2] = {
            {.r = inner.r, .g = inner.g, .b = inner.b},
            {.r = outer.r, .g = outer.g, .b = outer.b},
        };
        rc = led_strip_update_rgb(led_strip, pixels, ARRAY_SIZE(pixels));
        if (rc < 0) {
            LOG_ERR("Failed to update LEDs: %d", rc);
            state.last_valid = false;
            /* Still fall through to cut the rail when everything should be
             * off: cutting power is what actually blanks the LEDs. */
            if (any_on) {
                goto out;
            }
        } else {
            state.last_inner = inner;
            state.last_outer = outer;
            state.last_valid = true;
        }
    }

    if (!any_on) {
        int off_rc = gpio_pin_set_dt(&led_power, 0);
        if (off_rc < 0) {
            LOG_ERR("Failed to disable LED power: %d", off_rc);
            rc = off_rc;
            goto out;
        }
        state.rail_on = false;
        state.last_valid = false;
    }

out:
    k_mutex_unlock(&render_mutex);
    return rc;
}

static int force_led_power_off(void) {
    k_mutex_lock(&render_mutex, K_FOREVER);

    int rc = gpio_pin_set_dt(&led_power, 0);
    if (rc < 0) {
        LOG_ERR("Failed to force LED power off: %d", rc);
    } else {
        state.rail_on = false;
        state.last_valid = false;

        k_mutex_lock(&state_mutex, K_FOREVER);
        state.inner_active = false;
        state.outer_active = false;
        state.cur_inner = OFF;
        state.cur_outer = OFF;
        state.tgt_inner = OFF;
        state.tgt_outer = OFF;
        k_mutex_unlock(&state_mutex);
    }

    k_mutex_unlock(&render_mutex);
    return rc;
}

/* Blocking soft-off confirmation blink, called by behavior_cornix_soft_off.c
 * on both halves right before zmk_pm_soft_off(). Bypasses render(): sleeping
 * is set first (so render() would force the pixels off) and the render loop
 * must not repaint mid-blink — holding render_mutex across the k_msleep()s
 * blocks it until the flash is done.
 */
void cornix_indicator_soft_off_flash(void) {
    if (!state.initialized) {
        return;
    }

    k_mutex_lock(&state_mutex, K_FOREVER);
    set_sleeping_locked(true);
    k_mutex_unlock(&state_mutex);
    k_work_cancel_delayable(&indicator_work);

    k_mutex_lock(&render_mutex, K_FOREVER);
    if (gpio_pin_set_dt(&led_power, 1) == 0) {
        if (!state.rail_on) {
            k_msleep(5);
        }
        state.rail_on = true;
        state.last_valid = false;

        static const struct led_rgb white = {.r = 20, .g = 20, .b = 20};
        for (int i = 0; i < 2; i++) {
            struct led_rgb pixels[2] = {white, white};
            led_strip_update_rgb(led_strip, pixels, ARRAY_SIZE(pixels));
            k_msleep(120);
            pixels[0] = (struct led_rgb){0};
            pixels[1] = (struct led_rgb){0};
            led_strip_update_rgb(led_strip, pixels, ARRAY_SIZE(pixels));
            k_msleep(80);
        }
    }
    k_mutex_unlock(&render_mutex);

    force_led_power_off();
}

static void indicator_work_handler(struct k_work *work) {
    int64_t now = k_uptime_get();
    struct color inner;
    struct color outer;
    bool animating;
    bool pending;
    bool sleeping;

    cornix_recovery_feed();

    bool vbus = nrf_power_usbregstatus_vbusdet_get(NRF_POWER);
    int sampled_soc = -1;
#if DT_HAS_CHOSEN(zmk_battery)
    /* Only outside ACTIVE, where ZMK's own battery timer is stopped, so the
     * two never fetch the ADC concurrently. */
    if (vbus && zmk_activity_get_state() != ZMK_ACTIVITY_ACTIVE &&
        now - last_charge_sample >= CHARGE_SAMPLE_MS && device_is_ready(battery_dev)) {
        struct sensor_value soc;
        last_charge_sample = now;
        if (sensor_sample_fetch_chan(battery_dev, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE) == 0 &&
            sensor_channel_get(battery_dev, SENSOR_CHAN_GAUGE_STATE_OF_CHARGE, &soc) == 0) {
            sampled_soc = CLAMP(soc.val1, 0, 100);
        }
    }
    /* Latest divider reading from whichever sampler ran last (ZMK's 300 s
     * timer while ACTIVE, the 60 s sample above otherwise); no ADC access. */
    uint16_t charge_mv = 0;
    struct sensor_value volts;
    if (vbus && device_is_ready(battery_dev) &&
        sensor_channel_get(battery_dev, SENSOR_CHAN_GAUGE_VOLTAGE, &volts) == 0) {
        charge_mv = (uint16_t)CLAMP(volts.val1 * 1000 + volts.val2 / 1000, 0, UINT16_MAX);
    }
#endif

    k_mutex_lock(&state_mutex, K_FOREVER);
    state.pending = false;

    set_charging_locked(vbus, now);
    if (sampled_soc >= 0) {
        set_battery_locked((uint8_t)sampled_soc);
    } else if (!state.battery_known) {
        set_battery_locked(zmk_battery_state_of_charge());
    }
#if DT_HAS_CHOSEN(zmk_battery)
    update_charge_full_locked(charge_mv, now);
#endif
    set_peer_connected_locked(read_peer_connected(), now);

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    set_ble_state_locked(zmk_ble_active_profile_index(), zmk_ble_active_profile_is_connected(),
                         now);
    update_reconnect_recovery_locked(now);
#endif

    refresh_low_battery_locked(now);

    bool inner_direct = false;
    bool outer_direct = false;

    if (state.sleeping) {
        state.inner_active = false;
        state.outer_active = false;
        state.tgt_inner = OFF;
        state.tgt_outer = OFF;
    } else {
        struct effect inner_fx = inner_effect(now);
        struct effect outer_fx = outer_effect(now);
        state.inner_active = effect_is_animated(inner_fx);
        state.outer_active = effect_is_animated(outer_fx);
        state.tgt_inner = effect_color(inner_fx, now);
        state.tgt_outer = effect_color(outer_fx, now);
        inner_direct = effect_is_direct(inner_fx);
        outer_direct = effect_is_direct(outer_fx);
    }

    state.cur_inner = inner_direct ? state.tgt_inner : approach(state.cur_inner, state.tgt_inner);
    state.cur_outer = outer_direct ? state.tgt_outer : approach(state.cur_outer, state.tgt_outer);
    inner = state.cur_inner;
    outer = state.cur_outer;
    animating = is_animating_locked();
    pending = state.pending;
    sleeping = state.sleeping;
#if IS_ENABLED(CONFIG_ZMK_SLEEP) && !IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    bool charge_keepalive_due = false;
    if (!state.sleeping && state.charging &&
        (!state.charge.full || elapsed_less_than(now, state.charge_since, NOTICE_MS)) &&
        now - last_charge_keepalive >= CHARGE_KEEPALIVE_MS) {
        last_charge_keepalive = now;
        charge_keepalive_due = true;
    }
#endif
    k_mutex_unlock(&state_mutex);

#if IS_ENABLED(CONFIG_ZMK_SLEEP) && !IS_ENABLED(CONFIG_USB_DEVICE_STACK)
    if (charge_keepalive_due) {
        /* Invoke outside state_mutex (activity_state_changed calls back into
         * indicator_listener). Transitions IDLE -> ACTIVE so ZMK's battery.c
         * samples on the low-prio queue while our !ACTIVE guard avoids racing. */
        zmk_listener_activity.callback(NULL);
    }
#endif

#if !IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    if (!sleeping) {
        peripheral_link_upkeep(read_peer_connected(), now);
    }
#endif

    render(inner, outer);

    if (sleeping && !animating && !pending) {
        return;
    }

    k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &indicator_work,
                                K_MSEC((animating || pending) ? ANIM_INTERVAL_MS
                                                             : IDLE_INTERVAL_MS));
}

static void indicator_kick(void) {
    if (atomic_get(&indicator_ready) != 0) {
        k_work_reschedule_for_queue(zmk_workqueue_lowprio_work_q(), &indicator_work, K_NO_WAIT);
    }
}

static int indicator_listener(const zmk_event_t *eh) {
    int64_t now = k_uptime_get();

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    const struct zmk_position_state_changed *position = as_zmk_position_state_changed(eh);
    if (position != NULL) {
        if (position->state) {
            k_mutex_lock(&state_mutex, K_FOREVER);
            last_key_activity = now;
            update_reconnect_recovery_locked(now);
            k_mutex_unlock(&state_mutex);
        }
        return ZMK_EV_EVENT_BUBBLE;
    }
#endif

    bool prefer_usb = false;
    bool entering_sleep = false;
    bool need_kick = false;

    k_mutex_lock(&state_mutex, K_FOREVER);

    const struct zmk_battery_state_changed *battery = as_zmk_battery_state_changed(eh);
    if (battery != NULL) {
        set_battery_locked(battery->state_of_charge);
    }

    const struct zmk_split_peripheral_status_changed *split =
        as_zmk_split_peripheral_status_changed(eh);
    if (split != NULL) {
        set_peer_connected_locked(split->connected, now);
    }

    const struct zmk_activity_state_changed *activity = as_zmk_activity_state_changed(eh);
    if (activity != NULL) {
        /* Keep low-frequency polling in IDLE so peripherals without USB events
         * can detect charging and show its animation. Stop only in deep sleep.
         */
        entering_sleep = activity->state == ZMK_ACTIVITY_SLEEP;
        set_sleeping_locked(entering_sleep);
    }

#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
#if IS_ENABLED(CONFIG_ZMK_USB)
    const struct zmk_usb_conn_state_changed *usb = as_zmk_usb_conn_state_changed(eh);
    if (usb != NULL) {
        /* VBUS charging is sampled in indicator_work_handler, so USB
         * plug/unplug must kick the worker immediately. */
        need_kick = true;
        /* ZMK's usb.c raises this event on every USB status callback,
         * including host suspend/resume, so prefer USB only on the edge into
         * HID-ready (plug-in / enumeration). Otherwise a manual &out OUT_TOG
         * to BLE would be reverted every time the host sleeps or wakes. */
        bool hid_ready = zmk_usb_is_hid_ready();
        if (hid_ready && !usb_hid_was_ready) {
            prefer_usb = true;
        }
        usb_hid_was_ready = hid_ready;
    }
#endif

    const struct zmk_ble_active_profile_changed *ble = as_zmk_ble_active_profile_changed(eh);
    if (ble != NULL) {
        set_ble_state_locked(ble->index, zmk_ble_active_profile_is_connected(), now);
    }

#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
    const struct zmk_hid_indicators_changed *indicators = as_zmk_hid_indicators_changed(eh);
    if (indicators != NULL) {
        set_caps_lock_locked((indicators->indicators & HID_INDICATOR_CAPS_LOCK) != 0);
    }
#endif

    update_reconnect_recovery_locked(now);
#endif

    if (state.pending) {
        need_kick = true;
    }
    k_mutex_unlock(&state_mutex);
    if (prefer_usb) {
        zmk_endpoint_set_preferred_transport(ZMK_TRANSPORT_USB);
    }
    if (entering_sleep) {
        force_led_power_off();
    }
    if (need_kick) {
        indicator_kick();
    }
    return ZMK_EV_EVENT_BUBBLE;
}

ZMK_LISTENER(cornix_indicator, indicator_listener);
ZMK_SUBSCRIPTION(cornix_indicator, zmk_battery_state_changed);
ZMK_SUBSCRIPTION(cornix_indicator, zmk_split_peripheral_status_changed);
ZMK_SUBSCRIPTION(cornix_indicator, zmk_activity_state_changed);
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
ZMK_SUBSCRIPTION(cornix_indicator, zmk_ble_active_profile_changed);
ZMK_SUBSCRIPTION(cornix_indicator, zmk_position_state_changed);
#if IS_ENABLED(CONFIG_ZMK_USB)
ZMK_SUBSCRIPTION(cornix_indicator, zmk_usb_conn_state_changed);
#endif
#if IS_ENABLED(CONFIG_ZMK_HID_INDICATORS)
ZMK_SUBSCRIPTION(cornix_indicator, zmk_hid_indicators_changed);
#endif

/* Track split-peripheral BLE links via Zephyr's public connection callbacks
 * instead of ZMK's private active_transport pointer. On the central half,
 * split links are always BT_CONN_ROLE_CENTRAL while host links are
 * BT_CONN_ROLE_PERIPHERAL. Keep the BT RX callback lock-free and kick the
 * indicator workqueue for immediate LED & reconnect-policy updates. */
static void indicator_bt_connected(struct bt_conn *conn, uint8_t err) {
    if (err != 0) {
        return;
    }

    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) != 0) {
        return;
    }

    if (info.role == BT_CONN_ROLE_CENTRAL) {
        atomic_inc(&peer_conn_count);
        indicator_kick();
    }
}

static void indicator_bt_disconnected(struct bt_conn *conn, uint8_t reason) {
    ARG_UNUSED(reason);

    struct bt_conn_info info;
    if (bt_conn_get_info(conn, &info) != 0) {
        return;
    }

    if (info.role == BT_CONN_ROLE_CENTRAL) {
        atomic_val_t prev;
        do {
            prev = atomic_get(&peer_conn_count);
            if (prev <= 0) {
                break;
            }
        } while (!atomic_cas(&peer_conn_count, prev, prev - 1));
        indicator_kick();
    }
}

BT_CONN_CB_DEFINE(cornix_indicator_bt_cb) = {
    .connected = indicator_bt_connected,
    .disconnected = indicator_bt_disconnected,
};
#endif

static int cornix_indicator_pm_action(const struct device *dev, enum pm_device_action action) {
    ARG_UNUSED(dev);

    switch (action) {
    case PM_DEVICE_ACTION_SUSPEND:
        k_mutex_lock(&state_mutex, K_FOREVER);
        set_sleeping_locked(true);
        k_mutex_unlock(&state_mutex);
        encoder_pins_suspend();
        return force_led_power_off();
    case PM_DEVICE_ACTION_RESUME:
        encoder_pins_resume();
        k_mutex_lock(&state_mutex, K_FOREVER);
        set_sleeping_locked(false);
        k_mutex_unlock(&state_mutex);
        indicator_kick();
        return 0;
    default:
        return -ENOTSUP;
    }
}

PM_DEVICE_DEFINE(cornix_indicator_pm_dev, cornix_indicator_pm_action);
DEVICE_DEFINE(cornix_indicator_pm_dev, "cornix_indicator_pm", NULL,
              PM_DEVICE_GET(cornix_indicator_pm_dev), NULL, NULL, POST_KERNEL,
              CONFIG_KERNEL_INIT_PRIORITY_DEFAULT, NULL);

#if !IS_ENABLED(CONFIG_USB_DEVICE_STACK) && IS_ENABLED(CONFIG_NRFX_POWER)
static void indicator_vbus_event_handler(nrfx_power_usb_evt_t event) {
    ARG_UNUSED(event);
    indicator_kick();
}
#endif

static int cornix_indicator_init(void) {
    if (!device_is_ready(led_strip)) {
        LOG_ERR("LED strip is not ready");
        return -ENODEV;
    }
    if (!gpio_is_ready_dt(&led_power)) {
        LOG_ERR("LED power control is not ready");
        return -ENODEV;
    }
    int rc = gpio_pin_configure_dt(&led_power, GPIO_OUTPUT_INACTIVE);
    if (rc < 0) {
        LOG_ERR("Failed to configure LED power: %d", rc);
        return rc;
    }

    int64_t now = k_uptime_get();
    state = (struct indicator_state){
        .pending = true,
        .ble_advertising = IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL),
        .ble_since = now,
        .peer_since = now,
        .charge_since = now,
        .low_alert_until = now,
        .low_next_alert = now,
    };

    k_work_init_delayable(&indicator_work, indicator_work_handler);
#if IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    k_work_init_delayable(&reconnect_recovery_work, reconnect_recovery_work_handler);
    k_work_init_delayable(&soft_heal_work, soft_heal_work_handler);
#endif
    state.initialized = true;
    atomic_set(&indicator_ready, 1);
#if !IS_ENABLED(CONFIG_USB_DEVICE_STACK) && IS_ENABLED(CONFIG_NRFX_POWER)
    static const nrfx_power_config_t power_cfg = {
        .dcdcen = (DT_PROP(DT_INST(0, nordic_nrf5x_regulator), regulator_initial_mode) ==
                   NRF5X_REG_MODE_DCDC),
    };
    static const nrfx_power_usbevt_config_t usbevt_cfg = {
        .handler = indicator_vbus_event_handler,
    };
    (void)nrfx_power_init(&power_cfg);
    nrfx_power_usbevt_init(&usbevt_cfg);
    nrfx_power_usbevt_enable();
#endif
    k_work_schedule_for_queue(zmk_workqueue_lowprio_work_q(), &indicator_work, K_MSEC(100));
    return 0;
}

SYS_INIT(cornix_indicator_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
