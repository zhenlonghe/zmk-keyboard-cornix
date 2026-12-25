# ZMK Keyboard for Cornix

**English** | [中文](./README_zh.md)

Community ZMK firmware for the Cornix split ergonomic keyboard, with full split-role configuration, battery power management, and Bluetooth central/peripheral setup per ZMK split guidelines.

## Features

- **Full 50-key layout** (`LAYOUT_50`) — 5 layers (Base / Number / Symbol / Nav / FN), home-row mods, layer-taps, and zero-latency (`0 ms`) eager key debounce with post-release refractory chatter protection.
- **EC11 rotary encoder** support (base layer: left = volume, right = external-display brightness via ⌃ + brightness).
- **No-SoftDevice flash layout** — flash `zmk.uf2` directly, no SoftDevice restore needed (since v2.3).
- **Multiple dongle options** via the `cornix_dongle_adapter` shield, plus an example display shield.
- **Zephyr 4.1 + LVGL 9** toolchain (since v2.7).
- **RGB LED indicator shield** (`cornix_indicator`) for battery / connection status (auto-dims and power-gates the LEDs; small extra power draw).
- **Balanced left/right battery life** (`cornix_left`) — phase-desynchronized split timing (`13.75 ms / latency 2`) stretches to `43.75 ms / latency 0` after 30s idle via a disconnect-safe two-step transition, paired with split-link-only dynamic TX power (`-4` to `+8 dBm`, 250 ms blackout/fade guard).
- **Reliability & recovery** (see below):
  - Two-stage BLE self-healing — lossless single/dual-link scan & advertising soft-kicks at 5s / 15s / 25s, backed by a 30s dual-disconnect cold-reboot fallback, gated on recent key activity.
  - Firmware-halt self-recovery — fatal errors cold-reboot instead of halting, backed by a 30s hardware watchdog and crash-loop guard.
  - Soft-off combo with single-key wake — press a cross-half combo to power down, press each half's encoder to wake.
- **Combos**: copy / paste on the base layer, plus the soft-off combo.

## Keymap

![Cornix keymap](draw/cornix_keymap.svg)

Generated from `config/cornix.keymap` by `python3 draw/gen_keymap.py`, which also writes an editable `draw/cornix_keymap.drawio.xml` and re-aligns the box-drawn key tables in the keymap's comments. Re-run it after changing the keymap; CI fails if the committed diagram or tables are stale.

What the status LEDs mean (image in Chinese; details in [RGB status indicator](#rgb-status-indicator)):

![Cornix status LED guide](draw/cornix_led_indicator.svg)

### Herdr / agent control keys (Codex Micro style)

The FN layer's left hand is a control cluster for [Herdr](https://herdr.dev), so one keystroke jumps to a coding agent the way the Codex Micro's agent keys do. The firmware only sends `⌃⌥` chords; Herdr's keybindings do the rest, so there is no extra firmware code, LED traffic or power cost.

| FN + key (left hand) | Sends | Herdr action |
|---|---|---|
| Caps, A, S, D, F, G | `⌃⌥1` … `⌃⌥6` | `focus_agent` → agent 1–6 |
| Shift | `⌃⌥A` | plugin `focus-attention.next` — jump to the agent that needs you most (blocked > done > idle) |
| Z / X | `⌃⌥P` / `⌃⌥N` | `previous_agent` / `next_agent` |
| C | `⌃⌥O` | `open_notification_target` |
| V | `⌃⌥L` | `last_pane` |
| B | `⌃⌥Z` | `zoom` |
| left encoder | `⌃⌥J` / `⌃⌥K` | `next_workspace` / `previous_workspace`, like the Codex Micro dial |

Host side, in `~/.config/herdr/config.toml` (install the plugin first with `herdr plugin install kuwa72/herdr-focus-attention`, then `herdr config check` and `herdr server reload-config`):

```toml
[keys]
focus_agent = "ctrl+alt+1..9"
previous_agent = "ctrl+alt+p"
next_agent = "ctrl+alt+n"
open_notification_target = "ctrl+alt+o"
last_pane = "ctrl+alt+l"
zoom = "ctrl+alt+z"
next_workspace = "ctrl+alt+j"
previous_workspace = "ctrl+alt+k"

[[keys.command]]
key = "ctrl+alt+a"
type = "plugin_action"
command = "kuwa72.focus-attention.next"
description = "Focus next agent needing attention"
```

The `⌃⌥` prefix is reserved for Herdr; keep it out of the other layers.

## Introduction to Boards and Shields

This repository contains the ZMK firmware configuration for the Cornix split keyboard. Below is an explanation of the different boards and shields available in this project:

### Boards

The project includes three main board definitions:

- **`cornix_left`**: The left half of the Cornix split keyboard, used when building firmware without a dongle configuration.
- **`cornix_right`**: The right half of the Cornix split keyboard, used for the slave side in split keyboard setup.
- **`cornix_ph_left`**: Alternative left half board configuration, specifically designed for use with a dongle setup.

### Shields

The project includes several specialized shields that provide additional functionality:

- **`cornix_dongle_adapter`**: Provides common functionality for the matrix and Bluetooth functionality for dongle configurations. This shield is required when using the Cornix with a custom dongle.
- **`cornix_dongle_eyelash`**: An example shield for setting up display device for the dongle board. This is used when the board doesn't already have `zephyr,display` in the device tree.
- **`cornix_indicator`**: A shield that enables RGB LED indicators for battery status and connection status. It gates LED power off when idle, so the extra power draw is modest.

---

This community firmware has been tested with Cornix using ZMK and provides full split-role configuration, battery power management, and Bluetooth central/peripheral setup per ZMK split guidelines


## warning：device breakdown recovery

the original cornix use flash layout without softdevice
so in the project. all board use nosd layout as default 

if you flash firmware into dongle and found it can't work with the original  firmware 
you have two solutions 

1. （recommend）flash the sd restore uf2 under the bootloader directory（its for nice nano 2 ，but i think it works for most of nrf52840 device） other boards https://github.com/hitsmaxft/Adafruit_nRF52_Bootloader/actions/runs/18398554358
2. build your firmware with snippet 'nrf52840-nosd', make zmk ignore soft device


## TODO LIST

- [x] 48-key layout with 2 encoders, since v2.0
- [x] ec11 encoder, since v2.2
- [x] no-SD image, since v2.3
- [x] support various of dongles
- [x] upgrade to zephyr4.1 and lvgl9, since v2.7 (`dongle_display` enabled; `dongle_screen` still disabled)
- [x] RGB status indicator (battery / charging / connection / caps-lock)
- [x] BLE dual-disconnect fast-recovery fallback
- [x] firmware-halt self-recovery (fatal-error cold reboot + hardware watchdog)
- [x] soft-off combo with single-key wake
- [ ] dongle-build soft off & combo (currently split-direct only)

## Reliability & Recovery

These features harden the wireless experience against rare BLE stalls and firmware halts. Design notes live under `docs/superpowers/specs/`.

- **Two-stage BLE self-healing** — Stage 1 performs lossless soft-kicks at 5s, 15s, and 25s when either the split link or the host link drops while the user is active (restarting stuck split passive scanning or stuck host advertising without dropping the healthy link or rebooting; capped at 3 attempts so an intentionally powered-off half rests quietly). Stage 2 keeps the 30s cold-reboot fallback when both links drop simultaneously and native reconnect + soft-kicks still haven't recovered; it arms only after both links were connected, cancels as soon as either link returns, and never fires under USB or during sleep. On its side, the right half retries advertising every 30s while it has no link.
- **No host connection-parameter requests** (`cornix_left`) — macOS 27 rejects ZMK's request on every connection, and in Zephyr 4.1 a rejected request leaves stale controller state that later drops the link mid-typing ([fixed upstream](https://github.com/zephyrproject-rtos/zephyr/commit/3e297898e5), not yet in ZMK's Zephyr fork). The left half therefore never asks and runs on the host's own parameters.
- **Firmware-halt self-recovery** — Zephyr's default fatal handler halts forever; this project overrides it to `LOG_PANIC()` + cold reboot. A 30s nRF52840 hardware watchdog (fed by the indicator work loop) also catches deadlocks and interrupt storms that never reach the fatal path. Fatal, watchdog, and CPU-lockup recoveries share a retained crash counter: three consecutive failures enter the bootloader instead of restarting forever (a crash too early to reach that check powers off on the fourth), while 60s of stable runtime clears the counter. These layers apply to both halves.
- **Soft-off with single-key wake** — a cross-half combo (base layer) powers both halves down into System OFF; pressing each half's encoder brings it back (the encoder switch sits alone on its matrix column and is stiff, so it is hard to wake by accident). With the indicator shield, each half confirms with a white double-blink right before cutting power — a half that doesn't blink didn't receive the off command. Wake columns deliberately avoid the combo columns so a still-held combo key cannot immediately re-wake the board. Note: soft-off/combo is split-direct only for now — the dongle build does not yet define it.
- **Central awake-idle link power scaling** (`cornix_left`) — as BLE central, the left half cannot skip split connection events via peripheral latency. Typing runs at `13.75 ms / latency 2` (`41.25 ms` forced sync for RC-LFCLK drift, offset from 15 ms host HID intervals to avoid harmonic collisions); after 30s idle, `cornix_link_power.c` stretches the split link to `43.75 ms / latency 0` using a two-step update (dropping latency to `0` first so the right half listens on 6/6 events before the interval shifts, with a 1s watchdog and persistent backoff retries so updates never stall) and modulates split-link TX power across `-4 / 0 / +4 / +8 dBm` (250 ms Link-Layer packet-freshness & stall guard, keeping host links, advertising, scanning, and `cornix_right` at `+8 dBm`). The right half treats these typing parameters as activity, so 20 minutes of left-hand-only use no longer powers it off.


### RGB status indicator

Cornix has 2 addressable LEDs on each half — an **inner** and an **outer** pixel. The `cornix_indicator` shield drives them as a status indicator, reproducing the stock RMK firmware's behaviour. Enable it by adding the `cornix_indicator` shield to each half's build target.

All indications fade in and out smoothly, and every connection animation goes dark on its own after at most 60 s. Whenever both pixels are dark the shield cuts the LED power rail entirely, so a settled keyboard spends nearly all its time with the LEDs unpowered; deep sleep and soft-off force the rail off outright (soft-off first plays a white double-blink on both pixels as a power-off confirmation). The shield still costs somewhat more than the no-LED build (status polling, brief animations), but there is no steady LED drain.

**Inner LED — battery and charging (both halves); on the left half it also shows the split link.** Priority: charging > low battery > split link.

| State | Pattern |
| --- | --- |
| Charging | green breathing |
| Charge complete (still plugged) | solid green for 3 s, then off. Detected when the cell voltage holds steady near 4.2 V for 30 min (the charger's constant-voltage phase); a half already ≥ 95 % when plugged in counts as complete at once |
| Battery ≤ 20 % (not charging) | coral double-blink burst for 5 s, repeated every 5 min |
| Right half lost (left half only) | blue breathing, up to 60 s, then dark |
| Right half (re)connected (left half only) | soft blue double-pulse, then off |

**Outer LED — left half (central), host-facing.** The connect double-pulse wins over the advertising animation; caps lock shows when neither is active.

| State | Pattern |
| --- | --- |
| Host connected / profile switched | soft double-pulse in the profile colour, then off |
| Advertising (profile not connected) | profile-colour breathing, up to 60 s, then dark |
| Caps Lock on | solid amber while active |

Profile colours 0–4: sapphire, green, purple, red, pink. The default device (profile 0) is sapphire, so a wake-and-reconnect shows only blue-family pixels.

**Outer LED — right half (peripheral).**

| State | Pattern |
| --- | --- |
| Connected to the left half | soft blue double-pulse, then off |
| Searching for the left half | blue breathing, up to 60 s, then dark |

Each half shows its own battery on its inner LED.

### Keyboard status on macOS (`cornix`)

macOS only shows the left half's battery. `tools/cornix.swift` is a small CLI that reads everything from the left half's diagnostic service in one go: both halves' battery and charging, firmware parity, split/host link health, and both halves' crash logs. It needs a no-dongle setup with the keyboard connected to the Mac.

```bash
swiftc -O tools/cornix.swift -o /opt/homebrew/bin/cornix
cornix           # status (below)
cornix --json    # same, as JSON
```

```
Firmware  v4.1  (match)
Left      92%     4133 mV   up 11m13s
Right     95%     4159 mV   up 10m35s  charging
Host      BLE 0   15 ms     lat 22  RSSI -61 dBm   recoveries 0
Split     active  13.75 ms  lat 2   RSSI -68 dBm   recoveries 1  drops 1  TX +8 dBm
Crashes   none
```

`Host` is the link from the left half to the Mac; `Split` is the link from the left half to the right half.

The right half's numbers come from a snapshot the left half fetches over the split link; when it's stale, `cornix` waits up to 3 s for a fresh one. `--name` matches the device name (default `Cornix`), `--timeout` sets how many seconds to wait (default 8). The first run asks for Bluetooth access for your terminal.

**Crash log.** Every recovery reboot (fatal error, watchdog, CPU lockup) appends a record to a dedicated flash page on that half; it survives firmware updates and keeps up to 128 entries (a full page wraps on the next crash). `cornix` lists the newest entries of both halves (up to 15 on the left, 6 on the right):

```
Crashes   left 2  right 0
  left  #1 fatal  KERNEL_OOPS  pc=0x0001a2b4 lr=0x0001a1f9  fw 87bfb241  streak 1
  left  #2 watchdog  reset_cause=0x00000010  fw 87bfb241  streak 1
```

`fw` is the build's commit. To turn `pc`/`lr` into a source line, build that commit locally and run:

```bash
docker run --rm -v "$PWD/.build/zmk-docker:/work" zmkfirmware/zmk-build-arm:stable bash -c \
  '/opt/zephyr-sdk-*/arm-zephyr-eabi/bin/arm-zephyr-eabi-addr2line -fpe /work/zmk/app/build/cornix-left/zephyr/zmk.elf 0x0001a2b4'
```

Based on [Mighty Mitts](https://github.com/codyd51/Mighty-Mitts) (MIT).

## Supported Hardware: Cornix Split Keyboard

Cornix Split Tented Low‑Profile Ergo Keyboard (Jezail Funder)

Cornix is a Corne‑inspired split ergonomic keyboard featuring a compact 3×6 column‑staggered layout with six thumb‑cluster keys (three per half). It offers adjustable tenting angles at 10°, 18°, and 25°, allowing users to reduce wrist strain and find a custom ergonomic alignment

- **Split, column‑staggered layout** (3×6 + thumb cluster layout).
- **Adjustable tenting support** at 10°, 18°, 25° (hardware‑based, no firmware hacks).
- **Kailh Choc V2 hot‑swap sockets** and support for LAK or LCK low‑profile keycaps.
- **Dual‑mode connectivity**: Wired USB‑C or Bluetooth wireless (left half as master).
- **Firmware**: Fully VIAL‑supported for keymaps and layer customization, stock firmware is RMK.
- Premium **CNC‑machined aluminum chassis**, custom damping foam, and portable storage pouch.

> this project owner is RMK contributor too, support RMK https://rmk.rs/ please

## --Bootloader Recovery Instructions--

-- The original RMK firmware removed the SoftDevice, so before flashing `zmk.uf2`, you need to restore the SoftDevice first. For specific steps, please refer to [bootloader/README.md](./bootloader/README.md). --

Since v2.3 this board' flash partitions has updated, removed SD (reducing sd partitionsize size from 150K to 4K), so You can flash firmware directly.

> You may need to reset fw by reset.uf2 from ealier version

> To roll back to the stock RMK firmware, flash the vendor's original `.uf2` (not included in this repository).

## 🔰 Easy Method: Clone This Repository and Build with GitHub Actions

If you're new to ZMK and don't want to deal with `west.yml` or module management, you can simply use this repository directly to customize your firmware.

### Steps

1. **Fork or Clone This Repository**
   - Click **Fork** in the top right to copy this repo to your GitHub account, or
   - Run `git clone` locally.

   > Forking is recommended, because GitHub Actions will automatically build your firmware.

2. **Edit Your Keymap**
   - Locate the keymap file in `config/cornix.keymap` (or whichever `.keymap` file you want to customize).
   - You can edit it directly or use the [ZMK Keymap Editor](https://nickcoutsos.github.io/keymap-editor/):
     - Open the editor and load your `.keymap` file.
     - Make changes with the visual editor.
     - Download the updated file and replace it in your repository.
     - Commit and push the changes to GitHub.

3. **Build with GitHub Actions**
   - After pushing, GitHub Actions will automatically run the build.
   - Once the workflow finishes, go to **Actions → your latest run → Artifacts** and download the firmware (`.uf2`) files.

4. **Flash Your Keyboard**
   - Put your board into UF2 bootloader mode (usually by double-tapping the reset button).
   - Drag and drop the `.uf2` file onto the mounted drive.

### Who Is This For?

- Beginners to ZMK
- Users who only want to customize keymaps
- Anyone who doesn't need to modify drivers or hardware definitions

## How to build Cornix Zmk firmware from scratch

This section will guide you through building the Cornix ZMK firmware from scratch using the official ZMK firmware development process.


### Prerequisites

Before starting, ensure you have the following:
- A GitHub account
- Git installed on your system
- Basic understanding of Git and GitHub
- Your Cornix keyboard PCBs ready

### Step 1: Initialize ZMK Config Repository

1. **Create a new repository** using the official ZMK config template:
   - Visit: https://github.com/zmkfirmware/unified-zmk-config-template
   - Click "Use this template" → "Create a new repository"
   - Name your repository (e.g., `cornix-zmk-config`)
   - Choose "Public" or "Private" as preferred
   - Click "Create repository"

2. **Clone your new repository locally**:
   ```bash
   git clone https://github.com/YOUR_USERNAME/YOUR_REPO_NAME.git
   cd YOUR_REPO_NAME
   ```

3. **Initialize ZMK development environment**:
   ```bash
   west init -l config/
   west update
   west zephyr-export
   ```

> **Important**: You should thoroughly read the ZMK documentation before proceeding, as ZMK firmware development has a learning curve.
> - ZMK Customization Guide: https://zmk.dev/docs/customization
> - ZMK Configuration: https://zmk.dev/docs/user-setup

### Step 2: Add Cornix Shield to Your Project

After initializing your zmk-config repository, follow the steps in the next section to integrate the Cornix shield.

## How to Add Cornix Shield to Existing ZMK Project

For users with existing zmk-config, add this repository dependency via west.yml and pull the latest version via west update:

### 1. Modify west.yml

Edit the `config/west.yml` file, add to the `manifest/remotes` section:

```yaml
remotes:
  - name: zmkfirmware
    url-base: https://github.com/zmkfirmware
  - name: cornix-shield
    url-base: https://github.com/zhenlonghe
```

Add to the `manifest/projects` section:

```yaml
projects:
  - name: zmk
    remote: zmkfirmware
    # Pin the same ZMK revision as this repo's config/west.yml:
    # the cornix_indicator shield links against ZMK-internal symbols.
    revision: <zmk SHA from zmk-keyboard-cornix/config/west.yml>
    import: app/west.yml
  - name: zmk-keyboard-cornix
    remote: cornix-shield
    revision: main
```

### 2. Update Dependencies

```bash
west update
```

### 3. Configure Build

Edit the `build.yaml` file, add:

> [!NOTE]
> 1. If you are using (default) cornix without dongle, choose "cornix_left", "cornix_right" and "cornix_settings_reset" (both halves share the same flash layout, so one reset image works for both).
> 2. If you are using cornix with dongle, choose "cornix_dongle", "cornix_left_for_dongle", "cornix_right" and "cornix_settings_reset".
> 3. The `cornix_indicator` shield is enabled by default for RGB status indicators, BLE dual-disconnect fallback, and halt recovery (animations time out and the LED rail is gated off when idle, so the extra power draw is modest; drop it for a minimal no-LED build).

```yaml
include:
  # Use cornix with dongle
  - board: nice_nano/nrf52840/zmk
    shield: cornix_dongle_adapter cornix_dongle_eyelash dongle_display
    snippet: nrf52840-nosd
    artifact-name: cornix_dongle

  - board: cornix_ph_left
    shield: cornix_indicator
    artifact-name: cornix_left_for_dongle

  # Use cornix without dongle
  - board: cornix_left
    shield: cornix_indicator
    artifact-name: cornix_left

  - board: cornix_right
    shield: cornix_indicator
    artifact-name: cornix_right

  - board: cornix_left
    shield: settings_reset
    artifact-name: cornix_settings_reset
```

### 4. Build Firmware

Use your preferred method to build

- no need to recover the sd since 2.3
- flash `cornix_settings_reset.uf2` on both sides of cornix
- flash left and right uf2 files
- reset both side at the same time.

### 5. Flash Firmware

Flash the generated `.uf2` files to the corresponding microcontroller:
- Left half: `build/left/zephyr/zmk.uf2`
- Right half: `build/right/zephyr/zmk.uf2`

## Dongle Adapter Shield for Custom Dongle Users

For users who want to create their own custom dongle configurations, this repository provides a adapter shield. The complete configuration for the Cornix dongle can use multiple shields:

1. **`cornix_dongle_adapter`** - This is the common shield for the matrix and Bluetooth functionality
2. **`dongle_display`** - This is the display module for the dongle screen (or another display project)
3. **`cornix_dongle_eyelash`** - This is an example shield for setting up display device for the board (if the board already has `zephyr,display` in the device tree, this display overlay shield is not needed)

The configuration in the `build.yaml` file shows how to use these shields for the eyelash dongle:
```yaml
include:
  # Use cornix with dongle
  - board: nice_nano/nrf52840/zmk
    shield: cornix_dongle_adapter cornix_dongle_eyelash dongle_display
    snippet: nrf52840-nosd
    artifact-name: cornix_dongle
```

To create a custom shield for the display part:
1. The `dongle_display` module is a module contains display widgets, included as part of the project dependencies via west or locally
2. If you need to create a custom shield for your display hardware, you can create a new shield that provides the appropriate display configuration. Here shows `cornix_dongle_eyelash` as an example
3. If your board already has `zephyr,display` in the device tree, you can omit the `cornix_dongle_eyelash` shield
4. Include your custom shield in the build configuration

For a custom dongle screen, add a target with your own display shield (here `my_dongle_display`) in place of `cornix_dongle_eyelash`:
```yaml
- board: nice_nano/nrf52840/zmk
  shield: cornix_dongle_adapter my_dongle_display dongle_display
  snippet: nrf52840-nosd
  artifact-name: my_cornix_dongle
```

To create a custom shield for your display:
1. Use `cornix_dongle_adapter` as the base shield for the matrix and Bluetooth functionality
2. Add your custom shield in the `build.yaml` file with the appropriate board and configuration
3. Use `cornix_dongle_eyelash` as an example and modify the display parts to match your custom board
4. You can copy the `cornix_dongle_eyelash` into your project's `boards/shield/` directory, and use the same name or rename it as a new shield

In `west.yml`, also add the `zmk-dongle-display` module, which provides the `dongle_display` shield:
```yaml
remotes:
  - name: zmkfirmware
    url-base: https://github.com/zmkfirmware
  - name: cornix-shield
    url-base: https://github.com/zhenlonghe
  - name: englmaxi
    url-base: https://github.com/englmaxi
```
```yaml
projects:
  - name: zmk
    remote: zmkfirmware
    # Pin the same ZMK revision as this repo's config/west.yml:
    # the cornix_indicator shield links against ZMK-internal symbols.
    revision: <zmk SHA from zmk-keyboard-cornix/config/west.yml>
    import: app/west.yml
  - name: zmk-keyboard-cornix
    remote: cornix-shield
    revision: main
  - name: zmk-dongle-display
    remote: englmaxi
    revision: main
```

## Build This Project Locally (Without west.yaml Dependency)

If you prefer to build this project locally without adding it as a dependency in your west.yaml, you can use the ZMK_EXTRA_MODULES cmake argument.

### Prerequisites

1. Have a working ZMK development environment set up
2. Clone this repository to a local directory

### Build Steps

1. **Clone this repository**:
   ```bash
   git clone https://github.com/zhenlonghe/zmk-keyboard-cornix.git
   ```

2. **Configure your ZMK build with the extra module**:

   Edit your `.west/config` file and add the cmake argument under the `[build]` section:

   ```ini
   [build]
   cmake-args = -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DZMK_EXTRA_MODULES=/full/absolute/path/to/zmk-keyboard-cornix
   ```

   Replace `/full/absolute/path/to/zmk-keyboard-cornix` with the actual absolute path where you cloned this repository.

3. **Build the firmware** (pass `-DZMK_CONFIG` to select the keymap directory, or use `./build-docker.sh [all|left|right|ph_left|reset]` directly):
   ```bash
   west build -b cornix_left -- -DSHIELD=cornix_indicator -DZMK_CONFIG=/full/absolute/path/to/zmk-keyboard-cornix/config
   west build -b cornix_right -- -DSHIELD=cornix_indicator -DZMK_CONFIG=/full/absolute/path/to/zmk-keyboard-cornix/config
   ```

This method allows you to use the Cornix shield without modifying your existing ZMK configuration's west.yaml file.
