#ifndef CORNIX_RECOVERY_H
#define CORNIX_RECOVERY_H

#include <stddef.h>
#include <stdint.h>

/* Arms the hardware watchdog on first call, then feeds it. Call from the
 * indicator work loop so the watchdog only runs while the feeder is alive.
 */
void cornix_recovery_feed(void);

/* Crash log: one 32-byte record per recovery reset, appended to the
 * crash_log_partition flash page (nrf_e73.dtsi). Layout is also decoded by
 * tools/cornix-battery.swift --crashes; bump CORNIX_CRASH_LOG_VERSION if it
 * changes.
 */
#define CORNIX_CRASH_LOG_VERSION 1
#define CORNIX_CRASH_MAGIC 0xC4A5B100U
#define CORNIX_CRASH_MAGIC_MASK 0xFFFFFF00U

enum cornix_crash_kind {
    CORNIX_CRASH_FATAL = 1,    /* k_sys_fatal_error_handler: fault, oops, stack overflow */
    CORNIX_CRASH_WATCHDOG = 2, /* hardware watchdog reset (RESETREAS.DOG) */
    CORNIX_CRASH_LOCKUP = 3,   /* CPU lockup reset (RESETREAS.LOCKUP) */
};

struct cornix_crash_record {
    uint32_t magic_kind;  /* CORNIX_CRASH_MAGIC | enum cornix_crash_kind */
    uint32_t fw_hash;     /* first 8 hex digits of the build's git commit */
    uint32_t reason;      /* FATAL: K_ERR_* reason; otherwise 0 */
    uint32_t pc;          /* FATAL: faulting PC (0 if no exception frame) */
    uint32_t lr;          /* FATAL: faulting LR */
    uint32_t thread;      /* FATAL: address of the struct k_thread that faulted */
    uint32_t reset_cause; /* WATCHDOG/LOCKUP: Zephyr hwinfo RESET_* bits */
    uint32_t crash_count; /* consecutive-crash counter after this crash */
};

/* Fills out with a 4-byte header {version, record size, total count (u16
 * LE)} followed by the newest records, oldest first, as many as fit.
 * Returns the number of bytes written. */
size_t cornix_crash_log_read(uint8_t *out, size_t cap);

#endif
