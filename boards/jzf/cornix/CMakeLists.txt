zephyr_library()
# Unconditional: cornix.dtsi declares the csoff behavior for every cornix
# board, and soft off must keep working even without the indicator shield
# (the LED flash degrades to a weak no-op there).
zephyr_library_sources(../../shields/cornix_indicator/behavior_cornix_soft_off.c)
# Battery SoC driver for the vbatt node (nrf_e73.dtsi); compiles to nothing
# when SENSOR/ADC are off (settings_reset).
zephyr_library_sources(battery_cornix.c)
zephyr_library_sources_ifdef(
  CONFIG_SHIELD_CORNIX_INDICATOR
  ../../shields/cornix_indicator/cornix_indicator.c
  ../../shields/cornix_indicator/cornix_recovery.c
)
# Crash-log GATT readout: only the central is reachable by the host.
if(CONFIG_SHIELD_CORNIX_INDICATOR AND CONFIG_ZMK_SPLIT_ROLE_CENTRAL AND CONFIG_ZMK_BLE)
  zephyr_library_sources(../../shields/cornix_indicator/cornix_crash_gatt.c)
endif()
# Firmware revision (DIS) and commit hash (crash-log records), regenerated on
# every build into a header that only cornix_fw_rev.c includes; see
# gen_fw_rev.cmake. BYPRODUCTS makes Ninja restat the header, so an unchanged
# revision recompiles nothing and a changed one recompiles that one file.
set(cornix_fw_rev_dir ${CMAKE_CURRENT_BINARY_DIR}/cornix_generated)
add_custom_target(cornix_fw_rev
  COMMAND ${CMAKE_COMMAND}
    -DSRC_DIR=${CMAKE_CURRENT_LIST_DIR}
    -DOUT=${cornix_fw_rev_dir}/cornix_fw_rev_generated.h
    -P ${CMAKE_CURRENT_LIST_DIR}/gen_fw_rev.cmake
  BYPRODUCTS ${cornix_fw_rev_dir}/cornix_fw_rev_generated.h
  VERBATIM
)
add_dependencies(${ZEPHYR_CURRENT_LIBRARY} cornix_fw_rev)
zephyr_library_sources(cornix_fw_rev.c)
zephyr_library_include_directories(${cornix_fw_rev_dir})
# Don't bring back the idle-aware split link (cornix_split_params.c, removed;
# see git history) as-is: its ACTIVE -> IDLE connection update is issued while
# the peripheral runs latency 3, and Zephyr's controller sets the instant only
# latency + 6 events ahead, so
# the right half gets ~2 listening chances before the switch. Missing both
# desyncs the link and drops the split until supervision timeout + reconnect,
# which showed up as occasional right-half disconnects.
zephyr_library_include_directories(${ZEPHYR_BASE}/drivers)
zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)
