# ZMK Keyboard Cornix

[中文](./README.md) | **English**

Community ZMK firmware for the Cornix split ergonomic keyboard (Jezail Funder). Supports both split-direct (no-dongle) and custom dongle setups, with a full keymap, RGB status indicators, wireless reliability and battery tuning, and a macOS diagnostics CLI.

## Features

- **Full 50-key layout & dual encoders**: `LAYOUT_50` with 5 layers (Base / Number / Symbol / Red / Green), home-row mods, layer-taps, base-layer copy/paste combos, and EC11 rotary encoders (left = volume, right = external-display brightness via `⌃` + brightness).
- **Zero-latency debounce**: `0 ms` eager press response with a post-release refractory window to suppress switch chatter.
- **RGB status indicator (`cornix_indicator`)**: mirrors stock RMK indicator patterns for battery, charging, connection, and Caps Lock; powers off the LED rail completely whenever both LEDs are dark.
- **Balanced left/right battery life (`cornix_left`)**: phase-desynchronized typing cadence (`13.75 ms / latency 2`) stretches to `43.75 ms / latency 0` after 30 s idle via a disconnect-safe two-step update, paired with split-link-only dynamic TX power (`-4` to `+8 dBm`).
- **Wireless self-healing & halt recovery**: two-stage BLE disconnect recovery, fatal-error cold reboot, 30 s hardware watchdog with crash-loop guard, and a cross-half soft-off combo with encoder wake.
- **No-SoftDevice flash layout**: flash `zmk.uf2` directly with no SoftDevice restore required (since v2.3); built on Zephyr 4.1 + LVGL 9 with support for custom dongles.

## Keymap

![Cornix keymap](draw/cornix_keymap.svg)

Generated from `config/cornix.keymap` by `python3 draw/gen_keymap.py`, which also writes an editable `draw/cornix_keymap.drawio.xml` and re-aligns the box-drawn key tables in the keymap's comments. Re-run after editing the keymap; CI fails if either is stale.

## RGB Status Indicator

Each half has two addressable LEDs — an **inner** and an **outer** pixel — enabled by adding the `cornix_indicator` shield to each half's build target. LEDs 1–4 in the [keymap diagram](#keymap) above show their positions and meanings (labels in Chinese; full English reference below). All effects fade smoothly, connection animations time out after at most 60 s, and the shield cuts the LED power rail whenever both pixels are dark or the keyboard enters deep sleep / soft-off (soft-off plays a white double-blink first to confirm power-down).

**Inner LED — battery & charging (both halves; also split link on the left half).** Priority: charging > low battery > split link.

| State | Pattern |
| --- | --- |
| Charging | Green breathing |
| Charge complete (still plugged) | Solid green for 3 s, then off. Triggered once cell voltage stays near 4.2 V for 30 min (CV phase), or immediately if already ≥95% when plugged in |
| Battery ≤20% (not charging) | Coral double-blink for 5 s, repeated every 5 min |
| Right half lost (left half only) | Blue breathing, up to 60 s, then off |
| Right half (re)connected (left half only) | Soft blue double-pulse, then off |

**Outer LED — left half (central, host-facing).** Connect pulses override advertising; Caps Lock shows when idle. Profile 0–4 colours are sapphire, green, purple, red, and pink; the default keymap only uses BT 0–2 (profile 0 is sapphire, so waking and reconnecting shows only blue tones).

| State | Pattern |
| --- | --- |
| Host connected / profile switched | Soft double-pulse in profile colour, then off |
| Advertising (profile disconnected) | Profile-colour breathing, up to 60 s, then off |
| Caps Lock on | Solid amber while active |

**Outer LED — right half (peripheral)**

| State | Pattern |
| --- | --- |
| Connected to left half | Soft blue double-pulse, then off |
| Searching for left half | Blue breathing, up to 60 s, then off |

## Wireless Reliability & Power Management

Designed to harden everyday wireless use against rare BLE stalls, firmware halts, and uneven left/right drain. Detailed specs live in `docs/superpowers/specs/`.

- **Two-stage BLE self-healing**: during active typing, if either the split or host link drops, Stage 1 issues lossless soft-kicks at 5 s, 15 s, and 25 s (restarting only stuck scanning or advertising without disturbing the healthy link; capped at 3 attempts so a powered-off half or sleeping host stays quiet). If both links were up and stay simultaneously disconnected for 30 s, Stage 2 triggers a cold-reboot fallback (cancelled as soon as either link returns; disabled under USB or sleep). The right half retries advertising every 30 s while disconnected.
- **No host connection-parameter requests (`cornix_left`)**: macOS 27 rejects ZMK's parameter request on every connection, and in Zephyr 4.1 a rejected request leaves stale controller state that later drops the link mid-typing ([fixed upstream](https://github.com/zephyrproject-rtos/zephyr/commit/3e297898e5), not yet in ZMK's Zephyr fork). The left half therefore runs on the host's parameters directly.
- **Firmware-halt self-recovery**: overrides Zephyr's default halt-forever fatal handler with `LOG_PANIC()` + cold reboot, backed by a 30 s nRF52840 hardware watchdog (fed by the indicator loop alongside a system-workqueue heartbeat) to catch deadlocks and interrupt storms. Fatal, watchdog, and CPU-lockup resets share a retained crash counter: 3 consecutive failures enter the bootloader instead of rebooting endlessly (a crash too early to check powers off on the 4th), and 60 s of stable uptime clears the counter. Active on both halves.
- **Soft-off combo with encoder wake**: a cross-half base-layer combo puts both halves into System OFF, each confirming with a white double-blink right before cutting power (a half that doesn't blink missed the command). Press each half's encoder to wake (it sits alone on a stiff column deliberately separate from the combo columns to prevent accidental re-wake). *Split-direct only for now; not yet defined for dongle builds.*
- **Central awake-idle link power scaling (`cornix_left`)**: as BLE central, the left half cannot skip split events via peripheral latency. Typing runs at `13.75 ms / latency 2` (41.25 ms forced sync within the RC-LFCLK drift budget, offset from 15 ms host HID intervals); after 30 s idle, `cornix_link_power.c` transitions to `43.75 ms / latency 0` in two safe steps (zeroing latency first so the right half listens on every event before shifting the interval, guarded by a 1 s watchdog and exponential backoff). Split-link TX power also scales dynamically across `-4 / 0 / +4 / +8 dBm` with a 250 ms Link-Layer freshness guard that immediately restores `+8 dBm` on fade or blockage (host links, advertising, scanning, and `cornix_right` stay fixed at `+8 dBm`). The right half treats typing parameters as activity, so extended left-hand-only typing no longer powers it off.

## macOS Status & Diagnostics CLI (`cornix`)

macOS reports only the left half's battery. `tools/cornix.swift` is a single-file CLI that reads both halves' battery/charging state, firmware parity, host/split link metrics, and crash logs from the left half's diagnostic service in one call (requires a no-dongle setup connected to the Mac; first run prompts for terminal Bluetooth permission).

```bash
swiftc -O tools/cornix.swift -o /opt/homebrew/bin/cornix
cornix           # human-readable status (below)
cornix --json    # JSON output
```

```text
Firmware  v4.1  (match)
Left      92%     4133 mV   up 11m13s
Right     95%     4159 mV   up 10m35s  charging
Host      BLE 0   15 ms     lat 22  RSSI -61 dBm   recoveries 0
Split     active  13.75 ms  lat 2   RSSI -68 dBm   recoveries 1  drops 1  TX +8 dBm
Crashes   none
```

`Host` is the left-to-Mac link; `Split` is the left-to-right link. Right-half readings come from a snapshot fetched over the split link (if stale, `cornix` waits up to 3 s for a fresh one). Options: `--name` (default `Cornix`) and `--timeout` (default `8` s).

**Crash logs**: every recovery reset (fatal, watchdog, CPU lockup) appends a record to a dedicated flash page on that half that survives firmware flashes, holding up to 128 entries before wrapping. `cornix` displays the latest entries (up to 15 left, 6 right):

```text
Crashes   left 2  right 0
  left  #1 fatal  KERNEL_OOPS  pc=0x0001a2b4 lr=0x0001a1f9  fw 87bfb241  streak 1
  left  #2 watchdog  reset_cause=0x00000010  fw 87bfb241  streak 1
```

`fw` is the build's commit hash. To resolve `pc`/`lr` to source lines after building that commit locally:

```bash
docker run --rm -v "$PWD/.build/zmk-docker:/work" zmkfirmware/zmk-build-arm:stable bash -c \
  '/opt/zephyr-sdk-*/arm-zephyr-eabi/bin/arm-zephyr-eabi-addr2line -fpe /work/zmk/app/build/cornix-left/zephyr/zmk.elf 0x0001a2b4'
```

Inspired by [Mighty Mitts](https://github.com/codyd51/Mighty-Mitts) (MIT).

## Boards & Shields

| Kind | Name | Role |
| --- | --- | --- |
| Board | `cornix_left` | Left half (central), for split-direct setups |
| Board | `cornix_right` | Right half (peripheral), used in all setups |
| Board | `cornix_ph_left` | Left half (peripheral), for dongle setups |
| Shield | `cornix_indicator` | RGB status LEDs, BLE self-healing, halt recovery, and link power scaling |
| Shield | `cornix_dongle_adapter` | Common matrix and BLE configuration for custom dongles |
| Shield | `cornix_dongle_eyelash` | Example dongle display shield (omit if your board already defines `zephyr,display`) |

## Building & Flashing

### Option 1: Fork & GitHub Actions (Recommended)

Best for keymap customization without setting up a local toolchain:

1. **Fork this repository** to your GitHub account.
2. Edit `config/cornix.keymap` directly or via the [ZMK Keymap Editor](https://nickcoutsos.github.io/keymap-editor/), then run `python3 draw/gen_keymap.py` to keep the diagrams and comment tables in sync (checked by CI).
3. Push to GitHub and download the `.uf2` files from **Actions → latest run → Artifacts**.

### Option 2: Local Docker Build

Use the bundled helper script, which checks out the ZMK commit pinned in `config/west.yml`, builds the selected targets, and writes `.uf2` files to `firmware/` (auto-starts OrbStack or Docker Desktop on macOS):

```bash
./build-docker.sh [all|left|right|ph_left|reset]
```

> To build inside an existing local ZMK workspace without editing `west.yml`, add `-DZMK_EXTRA_MODULES=/path/to/zmk-keyboard-cornix` under `[build]` in `.west/config` and run `west build -b cornix_left -- -DSHIELD=cornix_indicator -DZMK_CONFIG=/path/to/zmk-keyboard-cornix/config`.

### Option 3: Integrate into an Existing ZMK Config

If you maintain your own config based on [unified-zmk-config-template](https://github.com/zmkfirmware/unified-zmk-config-template), add this repository to `config/west.yml` (include `zmk-dongle-display` only if you build a dongle with a screen):

```yaml
remotes:
  - name: zmkfirmware
    url-base: https://github.com/zmkfirmware
  - name: cornix-shield
    url-base: https://github.com/zhenlonghe
  - name: englmaxi
    url-base: https://github.com/englmaxi

projects:
  - name: zmk
    remote: zmkfirmware
    # Pin the same ZMK SHA as this repo's config/west.yml:
    # cornix_indicator links against ZMK-internal symbols.
    revision: <ZMK SHA from zmk-keyboard-cornix/config/west.yml>
    import: app/west.yml
  - name: zmk-keyboard-cornix
    remote: cornix-shield
    revision: main
  - name: zmk-dongle-display        # dongle display only
    remote: englmaxi
    revision: main
```

Run `west update`, then add the targets you need in `build.yaml` (drop `cornix_indicator` if you want a minimal no-LED build):

```yaml
include:
  # Split-direct (default): cornix_left + cornix_right + cornix_settings_reset
  - board: cornix_left
    shield: cornix_indicator
    artifact-name: cornix_left

  - board: cornix_right
    shield: cornix_indicator
    artifact-name: cornix_right

  # Both halves share the same flash layout, so one reset image works for both
  - board: cornix_left
    shield: settings_reset
    artifact-name: cornix_settings_reset

  # Dongle setup (optional): cornix_dongle + cornix_left_for_dongle + cornix_right + cornix_settings_reset
  # Replace cornix_dongle_eyelash with your own display shield (or omit if zephyr,display is already defined)
  - board: nice_nano/nrf52840/zmk
    shield: cornix_dongle_adapter cornix_dongle_eyelash dongle_display
    snippet: nrf52840-nosd
    artifact-name: cornix_dongle

  - board: cornix_ph_left
    shield: cornix_indicator
    artifact-name: cornix_left_for_dongle
```

### Flashing & Flash Recovery

- **Standard flashing**: double-tap each half's reset button to enter the UF2 bootloader, then drag and drop its `.uf2` file onto the mounted drive.
- **First flash or re-pairing**: flash `cornix_settings_reset.uf2` onto both halves first, flash the left and right firmware images, and reset both halves at the same time.
- **No-SoftDevice flash note**: since v2.3, all boards use a no-SoftDevice flash layout so `zmk.uf2` flashes directly. If flashing a dongle breaks compatibility with firmware that expects a SoftDevice, either:
  1. **Restore SoftDevice (recommended)**: flash the restore `.uf2` in `bootloader/` (for nice!nano v2 and most nRF52840 boards; see [bootloader/README.md](./bootloader/README.md), or [Adafruit_nRF52_Bootloader builds](https://github.com/hitsmaxft/Adafruit_nRF52_Bootloader/actions/runs/18398554358) for other boards).
  2. **Build without SoftDevice**: add the `nrf52840-nosd` snippet to your build so ZMK ignores SoftDevice.
- **Rolling back to stock firmware**: flash the vendor's original RMK `.uf2` (not included in this repository).

## Hardware & Credits

**Cornix** (Jezail Funder) is a Corne-inspired low-profile split ergonomic keyboard in a CNC-machined aluminum case, featuring a 3×6 column-staggered layout with 6 thumb keys, built-in 10° / 18° / 25° hardware tenting, Kailh Choc V2 hot-swap sockets, and USB-C / Bluetooth dual-mode connectivity.

Stock firmware is powered by [RMK](https://rmk.rs/) — thanks to the upstream community and all contributors.
