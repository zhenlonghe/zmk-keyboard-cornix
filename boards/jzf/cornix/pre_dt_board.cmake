#
# Copyright (c) 2024 The ZMK Contributors
# SPDX-License-Identifier: MIT
#

# Suppresses duplicate unit-address warning at build time for power, clock, acl and flash-controller
# https://docs.zephyrproject.org/latest/build/dts/intro-input-output.html

list(APPEND EXTRA_DTC_FLAGS "-Wno-unique_unit_address_if_enabled")

# Zephyr rebuilds .config from the fragments only when a .conf/_defconfig
# checksum changes; otherwise it feeds the old .config back to Kconfig, where
# every "# CONFIG_X is not set" line counts as a user choice. A default added
# to (or changed in) this board's Kconfig files would then be masked on an
# incremental build (build-docker.sh uses -p auto) while CI, which builds
# pristine, gets it. Drop .config whenever those files change. This costs no
# rebuild by itself: autoconf.h is only rewritten when its content changes.
#
# (The firmware revision string no longer goes through Kconfig at all; see
# cornix_fw_rev.c and gen_fw_rev.cmake.)
file(GLOB cornix_kconfig_files ${CMAKE_CURRENT_LIST_DIR}/Kconfig*)
list(SORT cornix_kconfig_files)
set(cornix_kconfig_hash "")
foreach(f ${cornix_kconfig_files})
  file(SHA256 ${f} h)
  string(APPEND cornix_kconfig_hash "${h}")
endforeach()
string(SHA256 cornix_kconfig_hash "${cornix_kconfig_hash}")
if(NOT DEFINED CACHE{CORNIX_KCONFIG_HASH} OR NOT CORNIX_KCONFIG_HASH STREQUAL cornix_kconfig_hash)
  file(REMOVE ${CMAKE_BINARY_DIR}/zephyr/.config)
endif()
set(CORNIX_KCONFIG_HASH "${cornix_kconfig_hash}" CACHE INTERNAL "")
