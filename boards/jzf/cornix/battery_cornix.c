/*
 * Cornix battery state-of-charge driver.
 *
 * ZMK's zmk,battery-voltage-divider (app/module/drivers/sensor/battery/
 * battery_voltage_divider.c at the pinned revision) with one change: the
 * millivolt -> percent conversion. ZMK maps 3.45-4.2 V linearly, which
 * tracks the curve above ~3.85 V but badly overstates the lower half: a LiPo
 * cell at 3.73 V has ~20% left where the linear map still shows 38%, and the
 * linear map only reaches 20% at 3.6 V, when the cell is nearly empty. With
 * the piecewise curve below, the indicator's 20% low-battery alert (and the
 * levels the host sees) line up with remaining capacity instead. Readings
 * also pass through cornix_mv_filter (battery_curve.h) so plateau noise
 * doesn't make the level wobble.
 *
 * The keyboard draws a few mA at most, so the open-circuit curve applies
 * without a load correction. ZMK's linear function can't be overridden (it
 * is a strong symbol in ZMK's battery_common.c), hence the copied driver.
 *
 * SPDX-License-Identifier: MIT
 */

#define DT_DRV_COMPAT zmk_cornix_battery_voltage_divider

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/adc.h>
#include <zephyr/drivers/sensor.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>
#include <hal/nrf_power.h>

#include "battery_curve.h"

/* settings_reset builds on cornix_left with BLE (and so battery reporting and
 * SENSOR) off; compile to nothing there, like ZMK's driver does. */
#if DT_HAS_COMPAT_STATUS_OKAY(DT_DRV_COMPAT) && IS_ENABLED(CONFIG_SENSOR) &&                    \
    IS_ENABLED(CONFIG_ADC)

LOG_MODULE_REGISTER(cornix_battery, CONFIG_SENSOR_LOG_LEVEL);

struct cbvd_config {
    uint8_t channel;
    uint32_t output_ohm;
    uint32_t full_ohm;
};

struct cbvd_data {
    const struct device *adc;
    struct adc_channel_cfg acc;
    struct adc_sequence as;
    int16_t adc_raw;
    uint16_t millivolts;
    uint8_t state_of_charge;
    struct cornix_mv_filter filter;
};

static int cbvd_sample_fetch(const struct device *dev, enum sensor_channel chan) {
    struct cbvd_data *data = dev->data;
    const struct cbvd_config *cfg = dev->config;

    if (chan != SENSOR_CHAN_GAUGE_VOLTAGE && chan != SENSOR_CHAN_GAUGE_STATE_OF_CHARGE &&
        chan != SENSOR_CHAN_ALL) {
        return -ENOTSUP;
    }

    int rc = adc_read(data->adc, &data->as);
    data->as.calibrate = false;
    if (rc != 0) {
        LOG_DBG("Failed to read ADC: %d", rc);
        return rc;
    }

    int32_t val = data->adc_raw;
    adc_raw_to_millivolts(adc_ref_internal(data->adc), data->acc.gain, data->as.resolution, &val);

    /* Single-ended SAADC readings can dip just below zero from offset noise
     * (battery absent or protection-tripped, half running on USB). Clamp
     * before the unsigned scaling, which would otherwise wrap a negative
     * reading to a huge voltage and report 100%. */
    if (val < 0) {
        val = 0;
    }
    uint16_t raw_mv = (uint16_t)MIN((uint64_t)val * cfg->full_ohm / cfg->output_ohm, UINT16_MAX);
    data->millivolts = cornix_mv_filter_update(&data->filter, raw_mv,
                                               nrf_power_usbregstatus_vbusdet_get(NRF_POWER));
    data->state_of_charge = cornix_lipo_mv_to_pct(data->millivolts);
    LOG_DBG("ADC raw %d ~ %d mV => %u mV (filtered %u mV), %u%%", data->adc_raw, val, raw_mv,
            data->millivolts, data->state_of_charge);
    return 0;
}

static int cbvd_channel_get(const struct device *dev, enum sensor_channel chan,
                            struct sensor_value *val) {
    const struct cbvd_data *data = dev->data;

    switch (chan) {
    case SENSOR_CHAN_GAUGE_VOLTAGE:
        val->val1 = data->millivolts / 1000;
        val->val2 = (data->millivolts % 1000) * 1000U;
        return 0;
    case SENSOR_CHAN_GAUGE_STATE_OF_CHARGE:
        val->val1 = data->state_of_charge;
        val->val2 = 0;
        return 0;
    default:
        return -ENOTSUP;
    }
}

static const struct sensor_driver_api cbvd_api = {
    .sample_fetch = cbvd_sample_fetch,
    .channel_get = cbvd_channel_get,
};

static int cbvd_init(const struct device *dev) {
    struct cbvd_data *data = dev->data;
    const struct cbvd_config *cfg = dev->config;

    if (!device_is_ready(data->adc)) {
        LOG_ERR("ADC is not ready");
        return -ENODEV;
    }

    data->as = (struct adc_sequence){
        .channels = BIT(0),
        .buffer = &data->adc_raw,
        .buffer_size = sizeof(data->adc_raw),
        .oversampling = 4,
        .calibrate = true,
        .resolution = 12,
    };

    /* Same as ZMK: 1/6 gain on the 0.6 V reference (3.6 V full scale), 40 us
     * acquisition — enough for the divider's ~574 kOhm source impedance. */
    data->acc = (struct adc_channel_cfg){
        .gain = ADC_GAIN_1_6,
        .reference = ADC_REF_INTERNAL,
        .acquisition_time = ADC_ACQ_TIME(ADC_ACQ_TIME_MICROSECONDS, 40),
        .input_positive = SAADC_CH_PSELP_PSELP_AnalogInput0 + cfg->channel,
    };

    return adc_channel_setup(data->adc, &data->acc);
}

BUILD_ASSERT(DT_NUM_INST_STATUS_OKAY(DT_DRV_COMPAT) == 1, "one Cornix battery node expected");
BUILD_ASSERT(!DT_INST_NODE_HAS_PROP(0, power_gpios),
             "power-gpios is not supported (the Cornix divider is always connected)");

static struct cbvd_data cbvd_data = {.adc = DEVICE_DT_GET(DT_INST_IO_CHANNELS_CTLR(0))};

static const struct cbvd_config cbvd_cfg = {
    .channel = DT_INST_IO_CHANNELS_INPUT(0),
    .output_ohm = DT_INST_PROP(0, output_ohms),
    .full_ohm = DT_INST_PROP(0, full_ohms),
};

DEVICE_DT_INST_DEFINE(0, cbvd_init, NULL, &cbvd_data, &cbvd_cfg, POST_KERNEL,
                      CONFIG_SENSOR_INIT_PRIORITY, &cbvd_api);

#endif
