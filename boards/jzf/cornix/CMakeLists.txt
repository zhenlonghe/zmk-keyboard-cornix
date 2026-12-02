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
# Commit stamped into each crash-log record (cornix_recovery.c), so a logged
# PC can be resolved against the matching build's zmk.elf. pre_dt_board.cmake
# re-runs CMake whenever HEAD moves, which keeps this current.
execute_process(
  COMMAND git -c safe.directory=* rev-parse --short=8 HEAD
  WORKING_DIRECTORY ${CMAKE_CURRENT_LIST_DIR}
  OUTPUT_VARIABLE cornix_git_hash
  OUTPUT_STRIP_TRAILING_WHITESPACE
  ERROR_QUIET
)
if(NOT cornix_git_hash MATCHES "^[0-9a-f]+$")
  set(cornix_git_hash 0)
endif()
zephyr_library_compile_definitions(CORNIX_GIT_HASH=0x${cornix_git_hash})
# Don't bring back the idle-aware split link (cornix_split_params.c, removed;
# see git history) as-is: its ACTIVE -> IDLE connection update is issued while
# the peripheral runs latency 3, and Zephyr's controller sets the instant only
# latency + 6 events ahead, so
# the right half gets ~2 listening chances before the switch. Missing both
# desyncs the link and drops the split until supervision timeout + reconnect,
# which showed up as occasional right-half disconnects.
zephyr_library_include_directories(${ZEPHYR_BASE}/drivers)
zephyr_library_include_directories(${APPLICATION_SOURCE_DIR}/include)
