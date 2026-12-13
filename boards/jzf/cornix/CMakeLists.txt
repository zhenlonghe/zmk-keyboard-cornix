zephyr_library()
# Unconditional: cornix.dtsi declares the csoff behavior for every cornix
# board, and soft off must keep working even without the indicator shield
# (the LED flash degrades to a weak no-op there).
zephyr_library_sources(../../shields/cornix_indicator/behavior_cornix_soft_off.c)
# Battery SoC driver for the vbatt node (nrf_e73.dtsi); compiles to nothing
# when SENSOR/ADC are off (settings_reset).
zephyr_library_sources(battery_cornix.c)
# Eager + post-release refractory matrix kscan driver (cornix.dtsi); compiles
# to nothing when KSCAN is off (settings_reset).
zephyr_library_sources_ifdef(CONFIG_KSCAN kscan_cornix_matrix.c)
zephyr_library_sources_ifdef(
  CONFIG_SHIELD_CORNIX_INDICATOR
  ../../shields/cornix_indicator/cornix_indicator.c
  ../../shields/cornix_indicator/cornix_recovery.c
)
# Central-only BLE features: crash-log & dual-half diagnostic GATT readout,
# two-step idle split connection scaling, and split-only dynamic TX power.
if(CONFIG_SHIELD_CORNIX_INDICATOR AND CONFIG_ZMK_SPLIT_ROLE_CENTRAL AND CONFIG_ZMK_BLE)
  zephyr_library_sources(
    ../../shields/cornix_indicator/cornix_crash_gatt.c
    ../../shields/cornix_indicator/cornix_ll_health.c
    ../../shields/cornix_indicator/cornix_link_power.c
  )
  # cornix_ll_health.c reads `ll_connected_get()` (`rssi_latest` and
  # `supervision_expire`) directly from Zephyr's `ll_sw_split` controller so
  # packet blackouts cannot mask link loss behind a frozen RSSI value.
  zephyr_library_include_directories(
    ${ZEPHYR_BASE}/subsys/bluetooth/controller
    ${ZEPHYR_BASE}/subsys/bluetooth/controller/include
    ${ZEPHYR_BASE}/subsys/bluetooth/controller/ll_sw
    ${ZEPHYR_BASE}/subsys/bluetooth/controller/ll_sw/nordic
    ${ZEPHYR_BASE}/subsys/bluetooth/controller/ll_sw/nordic/hci
  )
elseif(CONFIG_SHIELD_CORNIX_INDICATOR AND CONFIG_ZMK_BLE)
  # Peripheral-side diagnostic GATT characteristic fetched by cornix_left.
  zephyr_library_sources(../../shields/cornix_indicator/cornix_peer_diag_gatt.c)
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
# cornix_link_power.c replaces the earlier single-step cornix_split_params.c
# (removed in e441c8a4 because changing interval while latency > 0 left only
# ~2 listening slots before instant and hit Zephyr 4.1's ull_conn.c window-
# widening underflow). Never issue an interval change before dropping
# peripheral latency to 0 first; see split_params_policy.h.
zephyr_library_include_directories(${ZEPHYR_BASE}/drivers)
zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)
