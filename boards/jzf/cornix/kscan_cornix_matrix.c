/*
 * Cornix interrupt-driven GPIO matrix kscan driver with eager press and
 * post-release refractory debounce (cornix_debounce.h).
 *
 * Self-contained board driver modeled on ZMK's `zmk,kscan-gpio-matrix`
 * (batching raw GPIO port reads by port and disconnecting pins on PM suspend
 * for System OFF), swapping ZMK's symmetric integrator debouncer for
 * `cornix_debounce` so keydown fires at 0.0 ms without leaf-rebound double
 * presses.
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_cornix_kscan_gpio_matrix

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/drivers/kscan.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/sys/__assert.h>
#include <zephyr/sys/util.h>

#include "cornix_debounce.h"

#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT)

LOG_MODULE_REGISTER(cornix_kscan, CONFIG_KSCAN_LOG_LEVEL);

enum cornix_diode_dir {
    CORNIX_ROW2COL,
    CORNIX_COL2ROW,
};

struct cornix_kscan_gpio {
    struct gpio_dt_spec spec;
    size_t index;
};

struct cornix_kscan_gpio_list {
    struct cornix_kscan_gpio *gpios;
    size_t len;
};

struct cornix_kscan_port_state {
    const struct device *port;
    gpio_port_value_t value;
};

struct cornix_kscan_irq_cb {
    const struct device *dev;
    struct gpio_callback callback;
};

struct cornix_kscan_data {
    const struct device *dev;
    struct cornix_kscan_gpio_list inputs;
    kscan_callback_t callback;
    struct k_work_delayable work;
    struct cornix_kscan_irq_cb *irqs;
    int64_t scan_time;
    struct cornix_debounce_state *matrix_state;
};

struct cornix_kscan_config {
    struct cornix_kscan_gpio_list outputs;
    struct cornix_debounce_config debounce_cfg;
    size_t rows;
    size_t cols;
    int32_t scan_period_ms;
    uint16_t wait_before_inputs_us;
    uint16_t wait_between_outputs_us;
    enum cornix_diode_dir diode_dir;
};

static void sort_gpios_by_port(struct cornix_kscan_gpio_list *list) {
    /* Insertion sort (4 rows) so consecutive entries on the same GPIO port
     * share a single `gpio_port_get_raw()` register read per column strobe.
     */
    for (size_t i = 1; i < list->len; i++) {
        struct cornix_kscan_gpio cur = list->gpios[i];
        size_t j = i;
        while (j > 0 && (uintptr_t)list->gpios[j - 1].spec.port > (uintptr_t)cur.spec.port) {
            list->gpios[j] = list->gpios[j - 1];
            j--;
        }
        list->gpios[j] = cur;
    }
}

static int read_input_pin(const struct cornix_kscan_gpio *gpio,
                          struct cornix_kscan_port_state *port_state) {
    if (gpio->spec.port != port_state->port) {
        port_state->port = gpio->spec.port;
        int err = gpio_port_get_raw(port_state->port, &port_state->value);
        if (err) {
            return err;
        }
    }

    bool raw_high = (port_state->value & BIT(gpio->spec.pin)) != 0;
    bool active_low = (gpio->spec.dt_flags & GPIO_ACTIVE_LOW) != 0;
    return (raw_high != active_low) ? 1 : 0;
}

static int state_index_rc(const struct cornix_kscan_config *cfg, size_t row, size_t col) {
    __ASSERT(row < cfg->rows, "Invalid row %zu", row);
    __ASSERT(col < cfg->cols, "Invalid col %zu", col);
    return (int)((col * cfg->rows) + row);
}

static int state_index_io(const struct cornix_kscan_config *cfg, size_t in_idx, size_t out_idx) {
    return (cfg->diode_dir == CORNIX_ROW2COL) ? state_index_rc(cfg, out_idx, in_idx)
                                              : state_index_rc(cfg, in_idx, out_idx);
}

static int set_all_outputs(const struct device *dev, int value) {
    const struct cornix_kscan_config *cfg = dev->config;

    for (size_t i = 0; i < cfg->outputs.len; i++) {
        int err = gpio_pin_set_dt(&cfg->outputs.gpios[i].spec, value);
        if (err) {
            LOG_ERR("Failed to set output %zu to %d: %d", i, value, err);
            return err;
        }
    }
    return 0;
}

static int configure_input_irqs(const struct device *dev, gpio_flags_t flags) {
    const struct cornix_kscan_data *data = dev->data;

    for (size_t i = 0; i < data->inputs.len; i++) {
        const struct gpio_dt_spec *spec = &data->inputs.gpios[i].spec;
        int err = gpio_pin_interrupt_configure_dt(spec, flags);
        if (err) {
            LOG_ERR("Failed to configure IRQ on %s.%u: %d", spec->port->name, spec->pin, err);
            return err;
        }
    }
    return 0;
}

static int enable_matrix_irqs(const struct device *dev) {
    int err = configure_input_irqs(dev, GPIO_INT_LEVEL_ACTIVE);
    if (err) {
        return err;
    }
    return set_all_outputs(dev, 1);
}

static int disable_matrix_irqs(const struct device *dev) {
    int err = configure_input_irqs(dev, GPIO_INT_DISABLE);
    if (err) {
        return err;
    }
    return set_all_outputs(dev, 0);
}

static void irq_callback_handler(const struct device *port, struct gpio_callback *cb,
                                 gpio_port_pins_t pin) {
    ARG_UNUSED(port);
    ARG_UNUSED(pin);

    struct cornix_kscan_irq_cb *irq = CONTAINER_OF(cb, struct cornix_kscan_irq_cb, callback);
    struct cornix_kscan_data *data = irq->dev->data;

    disable_matrix_irqs(data->dev);
    data->scan_time = k_uptime_get();
    k_work_reschedule(&data->work, K_NO_WAIT);
}

static int kscan_cornix_read(const struct device *dev) {
    struct cornix_kscan_data *data = dev->data;
    const struct cornix_kscan_config *cfg = dev->config;
    uint16_t step_ms = (uint16_t)MAX(cfg->scan_period_ms, 1);

    for (size_t i = 0; i < cfg->outputs.len; i++) {
        const struct cornix_kscan_gpio *out_gpio = &cfg->outputs.gpios[i];

        int err = gpio_pin_set_dt(&out_gpio->spec, 1);
        if (err) {
            return err;
        }

        if (cfg->wait_before_inputs_us > 0U) {
            k_busy_wait(cfg->wait_before_inputs_us);
        }

        struct cornix_kscan_port_state port_state = {0};
        for (size_t j = 0; j < data->inputs.len; j++) {
            const struct cornix_kscan_gpio *in_gpio = &data->inputs.gpios[j];
            int active = read_input_pin(in_gpio, &port_state);
            if (active < 0) {
                gpio_pin_set_dt(&out_gpio->spec, 0);
                return active;
            }

            int index = state_index_io(cfg, in_gpio->index, out_gpio->index);
            cornix_debounce_update(&data->matrix_state[index], active != 0, step_ms,
                                   &cfg->debounce_cfg);
        }

        err = gpio_pin_set_dt(&out_gpio->spec, 0);
        if (err) {
            return err;
        }

        if (cfg->wait_between_outputs_us > 0U) {
            k_busy_wait(cfg->wait_between_outputs_us);
        }
    }

    bool continue_scan = false;
    for (size_t r = 0; r < cfg->rows; r++) {
        for (size_t c = 0; c < cfg->cols; c++) {
            struct cornix_debounce_state *st = &data->matrix_state[state_index_rc(cfg, r, c)];
            if (cornix_debounce_get_changed(st) && data->callback != NULL) {
                data->callback(dev, (uint32_t)r, (uint32_t)c, cornix_debounce_is_pressed(st));
            }
            continue_scan = continue_scan || cornix_debounce_is_active(st);
        }
    }

    if (continue_scan) {
        /* If the work queue was blocked, skip the missed scans: replaying them
         * back to back would squeeze the 8 + 6 ms debounce windows into about
         * a millisecond and let release bounce through as a second press. */
        data->scan_time = MAX(data->scan_time, k_uptime_get()) + cfg->scan_period_ms;
        k_work_reschedule(&data->work, K_TIMEOUT_ABS_MS(data->scan_time));
    } else {
        enable_matrix_irqs(dev);
    }

    return 0;
}

static void kscan_cornix_work_handler(struct k_work *work) {
    struct k_work_delayable *dwork = k_work_delayable_from_work(work);
    struct cornix_kscan_data *data = CONTAINER_OF(dwork, struct cornix_kscan_data, work);
    kscan_cornix_read(data->dev);
}

static int kscan_cornix_configure(const struct device *dev, kscan_callback_t callback) {
    struct cornix_kscan_data *data = dev->data;

    if (!callback) {
        return -EINVAL;
    }
    data->callback = callback;
    return 0;
}

static int kscan_cornix_enable(const struct device *dev) {
    struct cornix_kscan_data *data = dev->data;

    data->scan_time = k_uptime_get();
    return kscan_cornix_read(dev);
}

static int kscan_cornix_disable(const struct device *dev) {
    struct cornix_kscan_data *data = dev->data;

    k_work_cancel_delayable(&data->work);
    return disable_matrix_irqs(dev);
}

static int setup_pins(const struct device *dev) {
    struct cornix_kscan_data *data = dev->data;
    const struct cornix_kscan_config *cfg = dev->config;

    for (size_t i = 0; i < data->inputs.len; i++) {
        const struct cornix_kscan_gpio *gpio = &data->inputs.gpios[i];
        if (!device_is_ready(gpio->spec.port)) {
            return -ENODEV;
        }
        int err = gpio_pin_configure_dt(&gpio->spec, GPIO_INPUT);
        if (err) {
            return err;
        }
        struct cornix_kscan_irq_cb *irq = &data->irqs[gpio->index];
        irq->dev = dev;
        gpio_init_callback(&irq->callback, irq_callback_handler, BIT(gpio->spec.pin));
        gpio_remove_callback(gpio->spec.port, &irq->callback);
        err = gpio_add_callback(gpio->spec.port, &irq->callback);
        if (err) {
            return err;
        }
    }

    for (size_t i = 0; i < cfg->outputs.len; i++) {
        const struct gpio_dt_spec *spec = &cfg->outputs.gpios[i].spec;
        if (!device_is_ready(spec->port)) {
            return -ENODEV;
        }
        int err = gpio_pin_configure_dt(spec, GPIO_OUTPUT_INACTIVE);
        if (err) {
            return err;
        }
    }

    return 0;
}

#if IS_ENABLED(CONFIG_PM_DEVICE)
static int disconnect_all_pins(const struct device *dev) {
    const struct cornix_kscan_data *data = dev->data;
    const struct cornix_kscan_config *cfg = dev->config;

    for (size_t i = 0; i < data->inputs.len; i++) {
        int err = gpio_pin_configure_dt(&data->inputs.gpios[i].spec, GPIO_DISCONNECTED);
        if (err) {
            return err;
        }
    }
    for (size_t i = 0; i < cfg->outputs.len; i++) {
        int err = gpio_pin_configure_dt(&cfg->outputs.gpios[i].spec, GPIO_DISCONNECTED);
        if (err) {
            return err;
        }
    }
    return 0;
}

static int kscan_cornix_pm_action(const struct device *dev, enum pm_device_action action) {
    switch (action) {
    case PM_DEVICE_ACTION_SUSPEND: {
        int err = kscan_cornix_disable(dev);
        if (err) {
            return err;
        }
        return disconnect_all_pins(dev);
    }
    case PM_DEVICE_ACTION_RESUME: {
        int err = setup_pins(dev);
        if (err) {
            return err;
        }
        return kscan_cornix_enable(dev);
    }
    default:
        return -ENOTSUP;
    }
}
#endif /* CONFIG_PM_DEVICE */

static int kscan_cornix_init(const struct device *dev) {
    struct cornix_kscan_data *data = dev->data;

    data->dev = dev;
    sort_gpios_by_port(&data->inputs);
    k_work_init_delayable(&data->work, kscan_cornix_work_handler);

#if IS_ENABLED(CONFIG_PM_DEVICE)
    pm_device_init_suspended(dev);
#if IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)
    pm_device_runtime_enable(dev);
#endif
    return 0;
#else
    return setup_pins(dev);
#endif
}

static const struct kscan_driver_api kscan_cornix_api = {
    .config = kscan_cornix_configure,
    .enable_callback = kscan_cornix_enable,
    .disable_callback = kscan_cornix_disable,
};

#define CORNIX_INST_DIODE_DIR(n) DT_ENUM_IDX(DT_DRV_INST(n), diode_direction)
#define CORNIX_COND_DIR(n, r2c, c2r) COND_CODE_0(CORNIX_INST_DIODE_DIR(n), r2c, c2r)
#define CORNIX_ROWS_LEN(n) DT_INST_PROP_LEN(n, row_gpios)
#define CORNIX_COLS_LEN(n) DT_INST_PROP_LEN(n, col_gpios)
#define CORNIX_INPUTS_LEN(n) CORNIX_COND_DIR(n, (CORNIX_COLS_LEN(n)), (CORNIX_ROWS_LEN(n)))

#define CORNIX_ROW_GPIO_INIT(idx, n)                                                               \
    {.spec = GPIO_DT_SPEC_INST_GET_BY_IDX(n, row_gpios, idx), .index = idx}
#define CORNIX_COL_GPIO_INIT(idx, n)                                                               \
    {.spec = GPIO_DT_SPEC_INST_GET_BY_IDX(n, col_gpios, idx), .index = idx}
#define CORNIX_GPIO_LIST(arr) {.gpios = (arr), .len = ARRAY_SIZE(arr)}

#define CORNIX_KSCAN_INIT(n)                                                                       \
    BUILD_ASSERT(DT_INST_PROP(n, debounce_press_ms) <= CORNIX_DEBOUNCE_COUNTER_MAX,                \
                 "debounce-press-ms exceeds CORNIX_DEBOUNCE_COUNTER_MAX");                         \
    BUILD_ASSERT(DT_INST_PROP(n, debounce_release_ms) <= CORNIX_DEBOUNCE_COUNTER_MAX,              \
                 "debounce-release-ms exceeds CORNIX_DEBOUNCE_COUNTER_MAX");                       \
    BUILD_ASSERT(DT_INST_PROP(n, debounce_cooldown_ms) <= CORNIX_DEBOUNCE_COUNTER_MAX,             \
                 "debounce-cooldown-ms exceeds CORNIX_DEBOUNCE_COUNTER_MAX");                      \
                                                                                                   \
    static struct cornix_kscan_gpio cornix_kscan_rows_##n[] = {                                    \
        LISTIFY(CORNIX_ROWS_LEN(n), CORNIX_ROW_GPIO_INIT, (, ), n)};                               \
    static struct cornix_kscan_gpio cornix_kscan_cols_##n[] = {                                    \
        LISTIFY(CORNIX_COLS_LEN(n), CORNIX_COL_GPIO_INIT, (, ), n)};                               \
    static struct cornix_debounce_state                                                            \
        cornix_kscan_state_##n[CORNIX_ROWS_LEN(n) * CORNIX_COLS_LEN(n)];                           \
    static struct cornix_kscan_irq_cb cornix_kscan_irqs_##n[CORNIX_INPUTS_LEN(n)];                 \
                                                                                                   \
    static struct cornix_kscan_data cornix_kscan_data_##n = {                                      \
        .inputs = CORNIX_COND_DIR(n, (CORNIX_GPIO_LIST(cornix_kscan_cols_##n)),                    \
                                  (CORNIX_GPIO_LIST(cornix_kscan_rows_##n))),                      \
        .irqs = cornix_kscan_irqs_##n,                                                             \
        .matrix_state = cornix_kscan_state_##n,                                                    \
    };                                                                                             \
                                                                                                   \
    static const struct cornix_kscan_config cornix_kscan_cfg_##n = {                               \
        .outputs = CORNIX_COND_DIR(n, (CORNIX_GPIO_LIST(cornix_kscan_rows_##n)),                   \
                                   (CORNIX_GPIO_LIST(cornix_kscan_cols_##n))),                     \
        .debounce_cfg =                                                                            \
            {                                                                                      \
                .press_ms = DT_INST_PROP(n, debounce_press_ms),                                    \
                .release_ms = DT_INST_PROP(n, debounce_release_ms),                                \
                .cooldown_ms = DT_INST_PROP(n, debounce_cooldown_ms),                              \
            },                                                                                     \
        .rows = ARRAY_SIZE(cornix_kscan_rows_##n),                                                 \
        .cols = ARRAY_SIZE(cornix_kscan_cols_##n),                                                 \
        .scan_period_ms = DT_INST_PROP(n, debounce_scan_period_ms),                                \
        .wait_before_inputs_us = DT_INST_PROP(n, wait_before_inputs_us),                           \
        .wait_between_outputs_us = DT_INST_PROP(n, wait_between_outputs_us),                       \
        .diode_dir = CORNIX_INST_DIODE_DIR(n),                                                     \
    };                                                                                             \
                                                                                                   \
    PM_DEVICE_DT_INST_DEFINE(n, kscan_cornix_pm_action);                                           \
    DEVICE_DT_INST_DEFINE(n, &kscan_cornix_init, PM_DEVICE_DT_INST_GET(n),                         \
                          &cornix_kscan_data_##n, &cornix_kscan_cfg_##n, POST_KERNEL,              \
                          CONFIG_KSCAN_INIT_PRIORITY, &kscan_cornix_api);

DT_INST_FOREACH_STATUS_OKAY(CORNIX_KSCAN_INIT)

#endif /* DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) */
