/*
 * Firmware revision stamps, generated at build time by gen_fw_rev.cmake.
 *
 * This is the only file that includes the generated header, so a new commit
 * (or the tree going dirty) recompiles just this file. Kept out of Kconfig on
 * purpose: a CONFIG_ string lands in autoconf.h, which every file includes.
 */

#include <stdint.h>
#include <string.h>

#include <zephyr/init.h>
#include <zephyr/settings/settings.h>

#include "cornix_fw_rev_generated.h"

/* Short commit hash, stamped into crash-log records (cornix_recovery.c). */
const uint32_t cornix_fw_git_hash = CORNIX_GIT_HASH;

const char *cornix_fw_rev_str(void) { return CORNIX_FW_REV; }

#if IS_ENABLED(CONFIG_BT_DIS_FW_REV) && IS_ENABLED(CONFIG_BT_DIS_SETTINGS) &&                     \
    IS_ENABLED(CONFIG_SETTINGS_RUNTIME)
/*
 * DIS Firmware Revision (0x2A26), read by tools/cornix-battery --fw. DIS's
 * buffer starts out as CONFIG_BT_DIS_FW_REV_STR ("unknown"); the runtime
 * settings backend hands the string straight to DIS's "bt/dis" handler and
 * stores nothing, so settings_load later can't override it either (there is
 * no stored bt/dis/fw entry). Too long a string is truncated to
 * CONFIG_BT_DIS_STR_MAX by the handler.
 */
static int cornix_fw_rev_init(void) {
    (void)settings_runtime_set("bt/dis/fw", CORNIX_FW_REV, strlen(CORNIX_FW_REV));
    return 0;
}

SYS_INIT(cornix_fw_rev_init, APPLICATION, CONFIG_APPLICATION_INIT_PRIORITY);
#endif
