# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## What this repo is

Community ZMK firmware for the Cornix split ergonomic keyboard (nRF52840, Ebyte E73-2G4M08S1C module). It is a ZMK *module* (`zephyr/module.yml` sets `board_root`, `snippet_root` and `dts_root` to `.`) providing custom board definitions and shields, plus the user keymap under `config/`.

`firmware/` is **gitignored** — it is the local output directory for `build-docker.sh`. Released `.uf2` files come from GitHub Actions artifacts / tagged releases, not from the repo tree.

## Commands

### Build (local, Docker — primary method)

```bash
./build-docker.sh [all|left|right|ph_left|reset] [--update]
```

Clones/caches ZMK under `.build/zmk-docker/`, builds `cornix_left` + `cornix_right` (default `all`), `cornix_ph_left` (`ph_left`), or the shared `settings_reset` image (`reset`), and copies `.uf2` outputs into `firmware/`. ZMK is checked out at the SHA pinned in `config/west.yml` (re-fetched automatically when the pin changes), so local builds match CI; `--update` only re-runs `west update` for ZMK's own deps. It auto-starts OrbStack/Docker Desktop on macOS. It does not fetch `zmk-dongle-display` — dongle targets are CI-only.

### Keymap diagram

```bash
python3 draw/gen_keymap.py
```

Parses `config/cornix.keymap` and rewrites `draw/cornix_keymap.svg` (keymap + status-LED guide in one image, embedded in both READMEs), `draw/cornix_keymap.drawio.xml`, **and the box-drawn `//╭───┬───╮` key tables inside each layer's `bindings` in `config/cornix.keymap`** (columns sized across all layers, labels generated from the bindings). **Standard flow for any keymap change: edit the binding lines only, run the script, commit keymap + `draw/` together** — the `keymap-draw` CI job diffs both. Don't hand-align the tables; label tweaks go in `COMMENT_LABEL` (whole binding) / `COMMENT_KEY` (keycode) in the script. Diagram text lives in tables at the top of the script: `LAYER_NOTES` (corner notes per layer), `LEDS` (LED states — update when `cornix_indicator.c` effects change), `KEY_LABEL` / `BINDING_LABEL` / `ENCODER_LABEL`; colours and the four font sizes sit there too. Key geometry is an idealised, mirrored drawing (`half_geometry()`), not `cornix-layouts.dtsi`. SVG and draw.io come from one `Canvas`, so draw through it rather than editing either output.

### Tests

Pure-C policies (two-stage reconnect/soft-heal policy, battery SoC curve + EMA filter, two-step split link params, dynamic TX power, and eager+refractory key debounce) are unit-tested on the host (same commands as CI's `host-tests` job):

```bash
cc -Wall -Wextra -Werror -I. -o /tmp/policy_test tests/reconnect_policy_test.c && /tmp/policy_test
cc -Wall -Wextra -Werror -I. -o /tmp/battery_curve_test tests/battery_curve_test.c && /tmp/battery_curve_test
cc -Wall -Wextra -Werror -I. -o /tmp/split_params_policy_test tests/split_params_policy_test.c && /tmp/split_params_policy_test
cc -Wall -Wextra -Werror -I. -o /tmp/tx_power_policy_test tests/tx_power_policy_test.c && /tmp/tx_power_policy_test
cc -Wall -Wextra -Werror -I. -o /tmp/cornix_debounce_test tests/cornix_debounce_test.c && /tmp/cornix_debounce_test
```

These are the only tests that run in CI.

### Battery reader (macOS host tool)

`tools/cornix.swift` — single-file CoreBluetooth CLI (`swiftc -O tools/cornix.swift -o /opt/homebrew/bin/cornix`; `cornix [--json]`) that prints both halves' battery/charging, firmware parity, split/host link health and both crash logs from two characteristics of the left half's diagnostic service: `CORNIX_DIAG_CHAR_UUID` (`cornix_crash_gatt.c` builds it, with the right half's part fetched over the split link from `cornix_peer_diag_gatt.c`; layout in `cornix_diag.h`) and the left crash log. The left half refreshes its right-half snapshot only when the report is read, so the CLI re-reads every 300 ms (≤ 3 s) while the snapshot is stale. Firmware revision: `boards/jzf/cornix/gen_fw_rev.cmake` writes `git describe` + the short hash into a generated header on every build, included only by `cornix_fw_rev.c`, which injects the string into DIS at boot via `settings_runtime_set("bt/dis/fw")` (`BT_DIS_SETTINGS`) and exports the string/hash for diagnostics and crash records. **Keep the revision out of Kconfig** — a `CONFIG_` string lands in `autoconf.h` and forces a full rebuild on every commit. Separately, `pre_dt_board.cmake` drops `.config` when the board's `Kconfig*` files change, since Zephyr would otherwise keep a stale `.config` on `-p auto` builds and mask new defaults. Not built or tested in CI. There are no ZMK snapshot tests checked in.

### CI

- `.github/workflows/build.yml` — runs the host tests, the pin check and the keymap-draw check (fails if `draw/` is stale), then — only if all three pass — builds the `build.yaml` matrix via ZMK's reusable `build-user-config.yml`. Triggered on pushes touching `boards/`, `config/`, `draw/`, `dts/`, `tests/`, `build.yaml`, `zephyr/module.yml` or `build.yml`.
- `.github/workflows/release_with_tag.yml` — on `v*.*` tags, calls `build.yml` (`workflow_call`, so the host-test / pin / keymap checks gate the release too) and publishes a zip. A tag containing any letter (e.g. `v1.2-beta`) is marked prerelease.

**The ZMK revision is hardcoded in two places** — `config/west.yml` and the `build` job's `uses:` line in `build.yml`. Bump both together; the `pin-check` job fails CI if they drift.

## Architecture

### Boards (`boards/jzf/cornix/`)

Three targets, all nRF52840 on the E73 module, sharing `cornix.dtsi` → (`cornix-layouts.dtsi`, `cornix_sensors.dtsi`, `nrf_e73.dtsi`):

- **`cornix_left`** — left half as BLE/USB central (no-dongle setup).
- **`cornix_ph_left`** — left half as peripheral, for dongle setups.
- **`cornix_right`** — right half, always peripheral.

`cornix_left.dts` and `cornix_ph_left.dts` are identical one-line includes of `cornix_left_common.dtsi`; **the only difference between them is the `_defconfig` + `Kconfig.defconfig` role settings**.

Hardware facts that constrain edits:

- **No-SoftDevice flash layout.** Partitions in `nrf_e73.dtsi`: 4K stub, 840K code at `0x1000`, 4K crash log at `0xD3000`, 128K storage at `0xD4000` (unchanged since the original layout — keep it there), 48K boot. The board targets bake this in; the dongle/`nice_nano` targets in `build.yaml` get it via the `nrf52840-nosd` snippet. `.uf2` files flash directly.
- **RC-only LFCLK** — the E73 module has no 32.768 kHz crystal. Keep `CONFIG_CLOCK_CONTROL_NRF_K32SRC_RC` + `_RC_CALIBRATION`; never switch to XTAL.
- **Matrix**: `zmk,cornix-kscan-gpio-matrix` (`kscan_cornix_matrix.c` + host-tested `cornix_debounce.h`: `0 ms` eager press, `8 ms` release integrator, `6 ms` post-release refractory window against leaf rebound chatter), col2row, 4 rows × 7 cols per half. The two halves use *different, swapped* row/col pins (see each `.dts`); the right half applies `col-offset = <7>` onto the 14-column `default_transform`.
- `P0.05` (`AIN3`, `&adc 3`) is the `vbatt` voltage-divider input (never drive `P0.05` as GPIO; an old `pinmux.c` template that drove it low was removed). `vbatt` uses the board's own `zmk,cornix-battery-voltage-divider` driver (`battery_cornix.c`, built from the board `CMakeLists.txt`): ZMK's divider driver with ZMK's linear 3.45–4.2 V mapping swapped for the LiPo curve in `battery_curve.h` (host-tested). The indicator's 20% low threshold reads against that curve; charge-complete does **not** (charge current lifts the reading to ~95% right after plug-in) — it is a 30 min voltage plateau ≥ 4.10 V (`cornix_charge_update()` in the same header). There is no `CONFIG_BOARD_CORNIX` symbol — guard per-board code with `CONFIG_BOARD_CORNIX_LEFT`/`_RIGHT`/`_PH_LEFT`.
- P0.09/P0.10 (NFC pads) are matrix columns; `cornix.dtsi` sets `&uicr { nfct-pins-as-gpios; }` to keep them GPIOs.
- **Split-link timing**: halves need a forced sync every ~45 ms for RC-clock drift. `cornix_left` types at 13.75 ms / latency 2 (41.25 ms forced sync, slipping phase against 15 ms macOS HID to avoid 3:1 harmonic lock) and stretches to 43.75 ms / latency 0 after 30 s idle (`cornix_link_power.c`); the USB-powered dongle runs 7.5 ms / latency 5. **Never change split `interval` while `latency > 0`** — drop `latency` to 0 in a separate LLCP step first (see `split_params_policy.h` and `boards/jzf/cornix/CMakeLists.txt`). The right half stays awake while the link runs the typing parameters (`CORNIX_SPLIT_ACTIVE_*` in that header, asserted against the left defconfig).
- **Host link**: keep `CONFIG_BT_GAP_AUTO_UPDATE_CONN_PARAMS=n` on `cornix_left`. macOS rejects the request, and Zephyr 4.1 then drops the link later (stale `remote.incompat`, 0x24). When bumping ZMK, check whether its Zephyr fork has zephyr `3e297898e5` before re-enabling.
- Encoders (`alps,ec11`) are declared disabled in `cornix_sensors.dtsi` and enabled per-half in the `.dts`.
- Radio tuning convention: **both** sides default to `CONFIG_BT_CTLR_TX_PWR_PLUS_8` and disable `CONFIG_BT_CTLR_PHY_2M` (every link runs 1M PHY for its ~4 dB sensitivity advantage at range). `cornix_right`, host links, advertising, scanning, and fresh connections all stay fixed at +8 dBm; `cornix_left` enables `BT_CTLR_CONN_RSSI` + `BT_CTLR_TX_PWR_DYNAMIC_CONTROL` and modulates TX power **only on the split link** across `{-4, 0, +4, +8}` dBm, guarded at 250 ms via `cornix_ll_health.c` (consuming `rssi_latest` and checking `supervision_expire` so packet blackouts restore +8 dBm well inside the 2 s supervision timeout). The defconfigs carry the rationale in comments — read them before retuning.

### Shields (`boards/shields/`)

- **`cornix_indicator`** — holds all custom C in the repo; despite the name it also implements the reliability features:
  - `cornix_indicator.c` (~1050 lines) — RGB status LED engine (battery / charging / BLE profile / peer link / caps-lock), LED power-rail gating via `zmk,ext-power-generic`, hardware `NRFX_POWER` VBUS plug/unplug interrupts on `!USB_DEVICE_STACK` halves (`cornix_right` / `cornix_ph_left`), a `k_work_delayable` render loop, and the two-stage BLE self-healing driver (5s/15s/25s lossless single/dual-link scan & advertising soft-kick + 30s dual-disconnect cold-reboot fallback). Tracks central-side split links via Zephyr's `BT_CONN_CB_DEFINE` (`BT_CONN_ROLE_CENTRAL`) and links against some **ZMK-internal symbols** (`bt_central`, `update_advertising_work`, `zmk/workqueue.h`, `zmk_listener_activity`, …) — this is why the ZMK revision is pinned.
  - `cornix_recovery.c` — firmware-halt self-recovery: overrides `k_sys_fatal_error_handler` to cold-reboot instead of halting, a 30 s hardware watchdog armed lazily on the first feed from the indicator loop (fed only while a system-workqueue heartbeat is also fresh, so a wedged `k_sys_work_q` resets too), MPU stack guards (`CONFIG_HW_STACK_PROTECTION`) so overflows fault into that reboot path, and a crash counter retained in **GPREGRET2** (GPREGRET1 belongs to the UF2 bootloader). 3 consecutive crashes → `bootmode_set(BOOTLOADER)`; beyond that → lock-free System OFF to save the battery. Every recovery reset also appends a 32-byte record (kind, K_ERR reason, PC/LR, thread, reset cause, git hash) to the 4K `crash_log_partition` page carved from the end of the code partition in `nrf_e73.dtsi` — **don't move `storage_partition`** to make room for anything (it would wipe settings and bonds). Writes use raw NVMC registers (lock-free, from the fatal handler and EARLY init), never the flash driver. `cornix_crash_gatt.c` (central) and `cornix_peer_diag_gatt.c` (peripheral, layout in `cornix_diag.h`) expose crash logs (`--crashes`, up to 15 central records) and full dual-half telemetry (`--diag`) over GATT; crash record layout lives in `cornix_recovery.h`.
  - `reconnect_policy.h` — header-only pure state machines for Stage 1 lossless soft-heal kicks and Stage 2 dual-disconnect reboot fallback. **Keep it free of Zephyr dependencies** — `tests/reconnect_policy_test.c` compiles it standalone.
  - `cornix_link_power.c`, `cornix_ll_health.c`, `split_params_policy.h`, `tx_power_policy.h` (central only) — two-step idle split connection scaling (13.75 ms / lat 2 ↔ 43.75 ms / lat 0, zeroing latency before shifting interval, backed by a 1 s in-flight watchdog and capped exponential-backoff retries so transitions never stall) and split-link-only dynamic TX power (`-4 / 0 / +4 / +8` dBm: 15 s slow step-down, 250 ms RAM-level Link-Layer blackout/fade guard). **Keep both `*_policy.h` headers free of Zephyr dependencies** for host tests.
  - `cornix_indicator.overlay` enables `spi3` (WS2812 over SPIM at an effective 4 MHz, `0xF8`/`0x80` frames; a SPIM2 @ 8 MHz `0x7C`/`0x60` variant blanked the LEDs, see the `cornix.dtsi` comment) + `ws2812` + `led_power` (all declared `disabled` in the board dtsi) and exports the `status-ws2812` / `status-led-power` aliases the C code resolves via `DT_ALIAS`.
- **`cornix_dongle_adapter`** — matrix/BLE glue for custom dongle boards (`CONFIG_ZMK_SPLIT_BLE_CENTRAL_PERIPHERALS=2`, 7 BLE connections).
- **`cornix_dongle_eyelash`** — example display shield for a dongle board lacking `zephyr,display`.

**Non-obvious build wiring:** ZMK shields cannot contribute C sources, so `boards/jzf/cornix/CMakeLists.txt` compiles `../../shields/cornix_indicator/*.c` guarded by `CONFIG_SHIELD_CORNIX_INDICATOR`. Adding a new source file to the indicator shield means editing that board-level `CMakeLists.txt`, and the indicator code only ever builds for the `cornix_*` boards — never for dongle targets.

### Config (`config/`)

- `cornix.keymap` — 50-key layout, 5 layers (Base/Number/Symbol/Red/Green), home-row mods (`hml`/`hmr`, balanced flavor, cross-hand `hold-trigger-key-positions`), and the copy/paste combos. Red (left thumb) = arrows, BT 0–2 and the right-hand numpad; Green (right thumb) = bond clearing, output toggle, right-hand navigation/media. App-specific shortcuts belong in the host app's config, not in the keymap.
- **The cross-half soft-off combo is *not* in the keymap** — the `csoff` behavior and `soft_off_combo` (key positions 41+46, `split-peripheral-off-on-press`) live in `boards/jzf/cornix/cornix.dtsi`, and the matching System-OFF wake wiring (`zmk,gpio-key-wakeup-trigger`, driving col 6 — the encoder-press column, so each half wakes on its encoder press) lives in each half's `.dts`. The `csoff` driver is `boards/shields/cornix_indicator/behavior_cornix_soft_off.c` (built unconditionally; binding in `dts/bindings/behaviors/`) — a copy of ZMK's soft-off that white-double-blinks the LEDs first. The `.dts` comments explain why the wake column must not be a combo key's column — read them before touching soft off.
- `west.yml` — pins ZMK and `zmk-dongle-display` (dongle `dongle_display` shield) by SHA. Bump deliberately (see CI note above).

### Design docs

Reliability-feature specs and plans live under `docs/superpowers/specs/` and `docs/superpowers/plans/` (BLE reconnect recovery, firmware-halt recovery). Read these before touching recovery or reconnect code — they carry the failure analysis the code comments only summarize.

## Conventions

- `README.md` (Chinese, default) and `README_en.md` (English) are parallel docs with the same heading structure. Update both when changing user-facing documentation.
- Config files carry Chinese comments in places; match the surrounding language.
- Tuning changes to `.conf`/`_defconfig` are expected to come with a comment explaining the measurement or symptom that motivated them — follow that pattern.

## Agent skills

- **Issue tracker** — GitHub Issues on `zhenlonghe/zmk-keyboard-cornix` via the `gh` CLI. See `docs/agents/issue-tracker.md`.
- **Triage labels** — `needs-triage`, `needs-info`, `ready-for-agent`, `ready-for-human`, `wontfix`. See `docs/agents/triage-labels.md`.
- **Domain docs** — single-context layout (`CONTEXT.md` + `docs/adr/` at the repo root). Neither exists yet; per `docs/agents/domain.md`, proceed silently rather than flagging their absence.
