/*
 * Cornix firmware halt recovery.
 *
 * The reconnect policy in reconnect_policy.h only helps while the firmware is
 * still running. These two layers cover the halves wedging outright:
 *  - a fatal-error handler that cold-reboots instead of halting forever, and
 *  - a hardware watchdog fed from the indicator work loop.
 * Each recovery reset also leaves a record in a flash crash log, so a reboot
 * nobody saw can be diagnosed afterwards (cornix-battery --crashes).
 *
 * SPDX-License-Identifier: MIT
 */

#include <zephyr/device.h>
#include <zephyr/devicetree.h>
#include <zephyr/drivers/hwinfo.h>
#include <zephyr/fatal.h>
#include <zephyr/init.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/logging/log_ctrl.h>
#include <zephyr/retention/bootmode.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/sys/reboot.h>

#include <hal/nrf_nvmc.h>
#include <hal/nrf_power.h>

#include <string.h>

#include "cornix_recovery.h"

LOG_MODULE_REGISTER(cornix_recovery, CONFIG_ZMK_LOG_LEVEL);

#define CRASH_COUNT_GPREGRET_INDEX 1U
#define CRASH_COUNT_MAGIC 0xC0U
#define CRASH_COUNT_MAGIC_MASK 0xF0U
#define CRASH_COUNT_VALUE_MASK 0x0FU
#define CRASH_COUNT_LIMIT 3U
#define CRASH_COUNT_STABLE_MS 60000

/* GPREGRET1 is reserved for the UF2 bootloader magic. GPREGRET2 is otherwise
 * unused on Cornix and survives software and watchdog resets without a flash
 * write. Keep the fatal path lock-free because the kernel may already be
 * corrupted or holding a lock.
 */
static uint8_t crash_count_get(void) {
    uint8_t value = (uint8_t)nrf_power_gpregret_get(NRF_POWER, CRASH_COUNT_GPREGRET_INDEX);

    return (value & CRASH_COUNT_MAGIC_MASK) == CRASH_COUNT_MAGIC
               ? value & CRASH_COUNT_VALUE_MASK
               : 0;
}

static void crash_count_set(uint8_t count) {
    uint8_t value = count == 0 ? 0 : CRASH_COUNT_MAGIC | MIN(count, CRASH_COUNT_VALUE_MASK);

    nrf_power_gpregret_set(NRF_POWER, CRASH_COUNT_GPREGRET_INDEX, value);
}

static uint8_t crash_count_increment(void) {
    uint8_t count = crash_count_get();

    if (count < CRASH_COUNT_VALUE_MASK) {
        count++;
    }
    crash_count_set(count);
    return count;
}

static void crash_count_clear_work_handler(struct k_work *work) {
    ARG_UNUSED(work);

    if (crash_count_get() != 0) {
        crash_count_set(0);
        LOG_INF("Crash counter cleared after stable runtime");
    }
}

K_WORK_DELAYABLE_DEFINE(crash_count_clear_work, crash_count_clear_work_handler);

/* ---- Crash log -------------------------------------------------------------
 *
 * Append-only array of struct cornix_crash_record in one erased flash page.
 * Written with raw NVMC register access, never the flash driver: the fatal
 * handler can't take locks, and EARLY init runs before the driver (and the
 * radio it synchronises with) is up. The raw writes stall the CPU for ~41 us
 * per word, which only matters with the radio running — i.e. in the fatal
 * handler, which is about to reboot anyway.
 */
/* Short commit hash of this build (boards/jzf/cornix/cornix_fw_rev.c). */
extern const uint32_t cornix_fw_git_hash;

#define CRASH_LOG_NODE DT_NODELABEL(crash_log_partition)
#define CRASH_LOG_ADDR (DT_REG_ADDR(DT_NODELABEL(flash0)) + DT_REG_ADDR(CRASH_LOG_NODE))
#define CRASH_LOG_SIZE DT_REG_SIZE(CRASH_LOG_NODE)
#define CRASH_LOG_WORDS (sizeof(struct cornix_crash_record) / sizeof(uint32_t))
#define CRASH_LOG_SLOTS (CRASH_LOG_SIZE / sizeof(struct cornix_crash_record))

BUILD_ASSERT(CRASH_LOG_SIZE == 4096, "crash log must be exactly one nRF52840 flash page");
BUILD_ASSERT(sizeof(struct cornix_crash_record) == 32, "crash record layout changed");

static const volatile uint32_t *crash_log_slot(size_t i) {
    return (const volatile uint32_t *)(CRASH_LOG_ADDR + i * sizeof(struct cornix_crash_record));
}

static bool crash_log_slot_free(size_t i) {
    const volatile uint32_t *w = crash_log_slot(i);

    for (size_t j = 0; j < CRASH_LOG_WORDS; j++) {
        if (w[j] != 0xFFFFFFFFU) {
            return false;
        }
    }
    return true;
}

static bool crash_log_slot_valid(size_t i) {
    return (crash_log_slot(i)[0] & CORNIX_CRASH_MAGIC_MASK) == CORNIX_CRASH_MAGIC;
}

static void nvmc_wait_ready(void) {
    while (!nrf_nvmc_ready_check(NRF_NVMC)) {
    }
}

/* ~85 ms CPU stall. Caller restores NVMC.CONFIG. */
static void crash_log_erase_raw(void) {
    nvmc_wait_ready();
    nrf_nvmc_mode_set(NRF_NVMC, NRF_NVMC_MODE_ERASE);
    nrf_nvmc_page_erase_start(NRF_NVMC, CRASH_LOG_ADDR);
    nvmc_wait_ready();
}

/* Lock-free; safe in the fatal handler. Restores NVMC.CONFIG in case the
 * fault interrupted the flash driver between its mode switches.
 *
 * A full page is wrapped here, at write time, not at the next boot: erasing
 * at boot would wipe the record of the very crash that caused that boot. Only
 * called from EARLY init (radio not up yet) and the fatal handler (about to
 * reboot), so the erase's CPU stall is harmless. */
static void crash_log_append(const struct cornix_crash_record *rec) {
    size_t slot = 0;
    uint32_t saved_config = NRF_NVMC->CONFIG;

    while (slot < CRASH_LOG_SLOTS && !crash_log_slot_free(slot)) {
        slot++;
    }
    if (slot == CRASH_LOG_SLOTS) {
        crash_log_erase_raw();
        slot = 0;
    }

    const uint32_t *words = (const uint32_t *)rec;
    uint32_t addr = (uint32_t)crash_log_slot(slot);

    nvmc_wait_ready();
    nrf_nvmc_mode_set(NRF_NVMC, NRF_NVMC_MODE_WRITE);
    /* Magic word last: a reset mid-write leaves a slot that is neither free
     * nor valid, which crash_log_prepare() treats as corruption. */
    for (size_t j = CRASH_LOG_WORDS; j-- > 0;) {
        nrf_nvmc_word_write(addr + j * sizeof(uint32_t), words[j]);
        nvmc_wait_ready();
    }
    NRF_NVMC->CONFIG = saved_config;
}

/* EARLY init: wipe the page only if it holds anything but records and erased
 * slots (leftovers from older firmware, or a torn write). A full page is left
 * alone — crash_log_append() wraps it when the next record arrives. */
static void crash_log_prepare(void) {
    for (size_t i = 0; i < CRASH_LOG_SLOTS; i++) {
        if (!crash_log_slot_free(i) && !crash_log_slot_valid(i)) {
            uint32_t saved_config = NRF_NVMC->CONFIG;

            crash_log_erase_raw();
            NRF_NVMC->CONFIG = saved_config;
            return;
        }
    }
}

size_t cornix_crash_log_read(uint8_t *out, size_t cap) {
    const size_t rec_size = sizeof(struct cornix_crash_record);
    size_t total = 0;

    if (cap < 4) {
        return 0;
    }
    while (total < CRASH_LOG_SLOTS && crash_log_slot_valid(total)) {
        total++;
    }

    size_t fit = MIN(total, (cap - 4) / rec_size);
    size_t first = total - fit;

    out[0] = CORNIX_CRASH_LOG_VERSION;
    out[1] = (uint8_t)rec_size;
    sys_put_le16((uint16_t)total, &out[2]);
    memcpy(&out[4], (const void *)(uintptr_t)(CRASH_LOG_ADDR + first * rec_size), fit * rec_size);
    return 4 + fit * rec_size;
}

/* The BLE stack asserts via k_oops() (CONFIG_BT_ASSERT default), and Zephyr's
 * default handler halts with interrupts locked until a manual power cycle.
 * Reboot instead so a crashed half rejoins the split within seconds.
 */
void k_sys_fatal_error_handler(unsigned int reason, const struct arch_esf *esf) {

    uint8_t crash_count = crash_count_increment();

    struct cornix_crash_record rec = {
        .magic_kind = CORNIX_CRASH_MAGIC | CORNIX_CRASH_FATAL,
        .fw_hash = cornix_fw_git_hash,
        .reason = reason,
        .pc = esf != NULL ? esf->basic.pc : 0,
        .lr = esf != NULL ? esf->basic.lr : 0,
        .thread = (uint32_t)(uintptr_t)k_current_get(),
        .crash_count = crash_count,
    };
    crash_log_append(&rec);

    LOG_PANIC();
    LOG_ERR("Fatal error %u; recovery reboot %u/%u", reason, crash_count, CRASH_COUNT_LIMIT);

    /* A deterministic fatal before this module's SYS_INIT would reboot forever
     * without reaching the crash-loop check there. bootmode_set() may take a
     * mutex, so it cannot run here; strictly-greater-than gives the init path
     * one boot to claim the bootloader before a lock-free System OFF breaks
     * the loop and preserves the battery.
     */
    if (crash_count > CRASH_COUNT_LIMIT) {
        nrf_power_system_off(NRF_POWER);
    }
    sys_reboot(SYS_REBOOT_COLD);
}

/* Watchdog and CPU-lockup resets never run the fatal handler, and a
 * deterministic early crash never reaches the APPLICATION init below — so the
 * reset cause is sampled at EARLY init (register access only), where the count
 * can also break the loop with a lock-free System OFF. Strictly-greater-than
 * leaves the APPLICATION path one boot to claim the bootloader first.
 */
static int cornix_crash_count_early_init(void) {
    uint32_t reset_cause = 0;

    crash_log_prepare();

    if (hwinfo_get_reset_cause(&reset_cause) == 0) {
        /* RESETREAS is cumulative on nRF52, so clear it after sampling. */
        hwinfo_clear_reset_cause();

        if ((reset_cause & (RESET_WATCHDOG | RESET_CPU_LOCKUP)) != 0) {
            uint8_t crash_count = crash_count_increment();
            struct cornix_crash_record rec = {
                .magic_kind = CORNIX_CRASH_MAGIC | ((reset_cause & RESET_WATCHDOG) != 0
                                                        ? CORNIX_CRASH_WATCHDOG
                                                        : CORNIX_CRASH_LOCKUP),
                .fw_hash = cornix_fw_git_hash,
                .reset_cause = reset_cause,
                .crash_count = crash_count,
            };

            crash_log_append(&rec);

            if (crash_count > CRASH_COUNT_LIMIT) {
                nrf_power_system_off(NRF_POWER);
            }
        }
    }

    return 0;
}

SYS_INIT(cornix_crash_count_early_init, EARLY, 0);

static int cornix_crash_recovery_init(void) {
    uint8_t crash_count = crash_count_get();

    if (crash_count != 0) {
        LOG_ERR("Recovery boot %u/%u after fatal/watchdog/lockup", crash_count,
                CRASH_COUNT_LIMIT);
    }

    if (crash_count >= CRASH_COUNT_LIMIT) {
        LOG_ERR("Crash loop detected; entering bootloader");

        int rc = bootmode_set(BOOT_MODE_TYPE_BOOTLOADER);
        if (rc == 0) {
            crash_count_set(0);
            sys_reboot(SYS_REBOOT_WARM);
        }

        /* Never halt: a keyboard that keeps trying beats a bricked one that
         * drains its battery spinning in arch_system_halt().
         */
        LOG_ERR("Failed to enter bootloader: %d; continuing normal boot", rc);
        crash_count_set(0);
    }

    if (crash_count != 0) {
        k_work_schedule(&crash_count_clear_work, K_MSEC(CRASH_COUNT_STABLE_MS));
    }

    return 0;
}

SYS_INIT(cornix_crash_recovery_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);

#if IS_ENABLED(CONFIG_WATCHDOG)

#include <zephyr/drivers/watchdog.h>

/* Six times the indicator's awake-idle poll interval. */
#define RECOVERY_WDT_TIMEOUT_MS 30000

/* The feeder runs on ZMK's low-prio queue, but keymap/behavior processing,
 * kscan and most ZMK work run on the system workqueue. A wedged system queue
 * leaves the keyboard dead while the low-prio loop keeps feeding, so the feed
 * is also gated on a system-queue heartbeat. Two missed beats (vs. NVS/flash
 * work that blocks it for at most hundreds of ms) count as stuck; worst case
 * the SoC resets ~STALE + TIMEOUT after the queue wedges.
 */
#define SYSQ_HEARTBEAT_MS 10000
#define SYSQ_STALE_MS (2 * SYSQ_HEARTBEAT_MS)

static const struct device *const wdt = DEVICE_DT_GET(DT_NODELABEL(wdt0));

static bool wdt_attempted;
static int wdt_channel = -1;
static bool sysq_stale_logged;
/* 32-bit uptime so reads are atomic on Cortex-M4; unsigned subtraction keeps
 * the age correct across the 49-day wrap. */
static atomic_t sysq_last_beat;

static void sysq_heartbeat_handler(struct k_work *work);
static K_WORK_DELAYABLE_DEFINE(sysq_heartbeat_work, sysq_heartbeat_handler);

static void sysq_heartbeat_handler(struct k_work *work) {
    ARG_UNUSED(work);

    atomic_set(&sysq_last_beat, (atomic_val_t)k_uptime_get_32());
    k_work_schedule(&sysq_heartbeat_work, K_MSEC(SYSQ_HEARTBEAT_MS));
}

static bool sysq_alive(void) {
    uint32_t age = k_uptime_get_32() - (uint32_t)atomic_get(&sysq_last_beat);

    if (age <= SYSQ_STALE_MS) {
        sysq_stale_logged = false;
        return true;
    }
    if (!sysq_stale_logged) {
        sysq_stale_logged = true;
        LOG_ERR("System workqueue heartbeat stale (%u ms); withholding watchdog feed",
                (unsigned int)age);
    }
    return false;
}

/* Armed lazily from the first feed so a keyboard whose feeder never starts
 * (e.g. LED init failure keeps the indicator loop from running) degrades to
 * "no watchdog" instead of a 30-second reboot loop.
 */
static void arm_watchdog(void) {
    if (!device_is_ready(wdt)) {
        LOG_ERR("Watchdog is not ready");
        return;
    }

    const struct wdt_timeout_cfg cfg = {
        .window = {.min = 0, .max = RECOVERY_WDT_TIMEOUT_MS},
        .flags = WDT_FLAG_RESET_SOC,
    };

    int channel = wdt_install_timeout(wdt, &cfg);
    if (channel < 0) {
        LOG_ERR("Failed to install watchdog timeout: %d", channel);
        return;
    }

    /* Keep counting while the CPU idles so stalls are caught between key
     * presses. Deep sleep is System OFF, which stops LFCLK and with it the
     * watchdog; waking from it resets the SoC and re-arms through here.
     */
    int rc = wdt_setup(wdt, WDT_OPT_PAUSE_HALTED_BY_DBG);
    if (rc < 0) {
        LOG_ERR("Failed to start watchdog: %d", rc);
        return;
    }

    wdt_channel = channel;
    LOG_INF("Recovery watchdog armed (%d ms)", RECOVERY_WDT_TIMEOUT_MS);
}

void cornix_recovery_feed(void) {
    if (!wdt_attempted) {
        wdt_attempted = true;
        /* Seed the beat so the first feeds don't race the first heartbeat. */
        atomic_set(&sysq_last_beat, (atomic_val_t)k_uptime_get_32());
        k_work_schedule(&sysq_heartbeat_work, K_MSEC(SYSQ_HEARTBEAT_MS));
        arm_watchdog();
    }

    if (wdt_channel >= 0 && sysq_alive()) {
        wdt_feed(wdt, wdt_channel);
    }
}

#else

void cornix_recovery_feed(void) {}

#endif /* IS_ENABLED(CONFIG_WATCHDOG) */
