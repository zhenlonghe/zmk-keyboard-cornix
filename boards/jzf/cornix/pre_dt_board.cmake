#
# Copyright (c) 2024 The ZMK Contributors
# SPDX-License-Identifier: MIT
#

# Suppresses duplicate unit-address warning at build time for power, clock, acl and flash-controller
# https://docs.zephyrproject.org/latest/build/dts/intro-input-output.html

list(APPEND EXTRA_DTC_FLAGS "-Wno-unique_unit_address_if_enabled")

# Firmware revision for the BLE Device Information Service (0x2A26), so a
# flashed half can be matched to a commit (tools/cornix-battery.swift --fw
# reads it from the central). Kconfig.defconfig defaults
# CONFIG_BT_DIS_FW_REV_STR to $(CORNIX_FW_REV); the variable is passed through
# the environment because this runs before Kconfig.
#
# safe.directory: in Docker / CI the checkout is owned by another uid, and git
# refuses to read it without this. A checkout without tags (CI's depth-1
# clone) falls back to the short commit hash.
execute_process(
  COMMAND git -c safe.directory=* describe --tags --always --dirty
  WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
  OUTPUT_VARIABLE cornix_fw_rev
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
  RESULT_VARIABLE cornix_fw_rev_rc
)
if(NOT cornix_fw_rev_rc EQUAL 0 OR cornix_fw_rev STREQUAL "")
  set(cornix_fw_rev "unknown")
endif()
set(ENV{CORNIX_FW_REV} "${cornix_fw_rev}")
message(STATUS "Cornix firmware revision: ${cornix_fw_rev}")

# Zephyr only re-runs Kconfig when a .conf fragment's checksum changes, so an
# incremental build (build-docker.sh uses -p auto) would keep the previous
# commit's string. Drop the generated .config when the revision changes, which
# makes Kconfig regenerate it from the fragments exactly like a pristine
# build, and re-run CMake whenever HEAD moves. Also on the first configure
# of a build dir that predates this file, whose stale .config would otherwise
# keep "# CONFIG_BT_DIS_FW_REV is not set" as if it were a user setting.
if(NOT DEFINED CACHE{CORNIX_FW_REV_LAST} OR NOT CORNIX_FW_REV_LAST STREQUAL cornix_fw_rev)
  file(REMOVE ${CMAKE_BINARY_DIR}/zephyr/.config)
endif()
set(CORNIX_FW_REV_LAST "${cornix_fw_rev}" CACHE INTERNAL "")
execute_process(
  COMMAND git -c safe.directory=* rev-parse --absolute-git-dir
  WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
  OUTPUT_VARIABLE cornix_git_dir
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
)
foreach(f logs/HEAD index)
  if(cornix_git_dir AND EXISTS ${cornix_git_dir}/${f})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${cornix_git_dir}/${f})
  endif()
endforeach()
