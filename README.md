# ZMK Keyboard Cornix

**中文** | [English](./README_en.md)

面向 Cornix 分体式人体工学键盘（Jezail Funder）的社区 ZMK 固件。支持无适配器分体直连与自定义适配器两种形态，涵盖完整的键位配置、RGB 状态指示、无线可靠性与续航调优，以及 macOS 诊断工具。

## 核心特性

- **50 键完整布局与双旋钮**：`LAYOUT_50` 含 Base / Number / Symbol / Red / Green 五层，支持 Home-row Mods、Layer-Tap、基础层复制/粘贴 Combo，以及左右 EC11 旋钮（默认左音量、右外接显示器亮度）。
- **零延迟防抖**：按下 `0 ms` 即刻触发，释放后启用死区窗口防回弹连击，兼顾跟手与稳定。
- **RGB 状态指示（`cornix_indicator`）**：复现原厂 RMK 指示灯表意，涵盖电量、充电、连接与大写锁定；两灯熄灭后自动切断 LED 供电轨，无常亮耗电。
- **左右半均衡续航（`cornix_left`）**：打字态与主机错相运行（`13.75 ms / latency 2`），空闲 30 秒后经防断连两步切换拉长至 `43.75 ms / latency 0`，并配合分体链路专属的动态发射功率（`-4` 至 `+8 dBm`）。
- **无线自愈与停机恢复**：两段式 BLE 断链自愈、Fatal 错误冷重启、30 秒硬件看门狗与崩溃循环保护，以及跨半软关机 Combo 与旋钮唤醒。
- **免恢复 SoftDevice**：默认无 SoftDevice 闪存布局，直接拖入 `.uf2` 即可刷写；基于 Zephyr 4.1 + LVGL 9 工具链，兼容多种自定义适配器。

## 键位图

![Cornix 键位与指示灯](draw/cornix_keymap.svg)

由 `python3 draw/gen_keymap.py` 从 `config/cornix.keymap` 自动生成，同时输出可在 draw.io 编辑的 `draw/cornix_keymap.drawio.xml`，并重排键位文件内的注释框表。修改键位后请重新运行，CI 会校验两者是否同步。

## RGB 状态指示

Cornix 每半配备**内侧**与**外侧**两颗可寻址 LED，在构建目标中加入 `cornix_indicator` 扩展板即可启用；四颗灯的位置与含义见上方[键位图](#键位图)中的编号 1–4。所有灯效均平滑淡入淡出，连接类动画最长持续 60 秒后自动熄灭；两灯全灭或进入深睡、软关机时会自动切断 LED 供电轨（软关机断电前先以白色双闪确认），额外功耗极低。

**内侧 LED —— 电量与充电（两侧通用，左半兼显分体链路）**，优先级：充电 > 低电量 > 分体链路。

| 状态 | 灯效 |
| --- | --- |
| 充电中 | 绿色呼吸 |
| 充满（仍插电） | 绿色常亮 3 秒后熄灭。电池电压在 4.2 V 附近稳定 30 分钟（恒压阶段）即判为充满；插电时电量已 ≥95% 则直接视为充满 |
| 低电量（≤20% 且未充电） | 珊瑚色双闪 5 秒，每 5 分钟提醒一次 |
| 右半失联（仅左半） | 蓝色呼吸，最长 60 秒后熄灭 |
| 右半（重新）连上（仅左半） | 蓝色柔和双闪后熄灭 |

**外侧 LED —— 左半（主机侧）**，连接双闪优先于广播动画，空闲时显示大写锁定。Profile 0–4 对应颜色依次为蓝宝石、绿、紫、红、粉（默认键位只用 BT 0–2）；默认设备（Profile 0）为蓝宝石色，唤醒重连时通体呈蓝色系。

| 状态 | 灯效 |
| --- | --- |
| 连上主机 / 切换 Profile | 对应 Profile 颜色柔和双闪后熄灭 |
| 广播中（当前 Profile 未连接） | Profile 颜色呼吸，最长 60 秒后熄灭 |
| Caps Lock 开启 | 琥珀色常亮 |

**外侧 LED —— 右半（从机侧）**

| 状态 | 灯效 |
| --- | --- |
| 已连上左半 | 蓝色柔和双闪后熄灭 |
| 寻找左半中 | 蓝色呼吸，最长 60 秒后熄灭 |

## 无线可靠性与电源管理

针对日常使用中偶发的 BLE 断链、固件卡死与左右半续航失衡做了专项加固，详细设计见 `docs/superpowers/specs/`。

- **两段式 BLE 断链自愈**：活跃输入期间，若分体或主机任一链路异常断开，第 5s / 15s / 25s 先执行无损软自愈（仅重启卡住的扫描或广播，不干扰另一条正常链路，最多 3 次；主动关机右半或主机休眠时保持静默）。若双链路曾连通且同时断满 30 秒仍未恢复，再触发一次冷重启兜底（任一链路恢复即取消，USB 模式或睡眠期间不触发）。右半离线时每 30 秒自动重试广播。
- **跳过主机连接参数请求（`cornix_left`）**：macOS 27 每次连接都会拒绝 ZMK 的参数更新请求，而 Zephyr 4.1 被拒后会残留控制器状态并导致打字中途断连（[上游已修复](https://github.com/zephyrproject-rtos/zephyr/commit/3e297898e5)，ZMK 分支尚未合入）。左半因此不再主动请求，直接沿用主机参数。
- **固件停机自恢复**：将 Zephyr 默认的 fatal 永久死机覆盖为 `LOG_PANIC()` + 冷重启，并配备 30 秒 nRF52840 硬件看门狗（由指示灯循环喂狗，同时监测系统工作队列心跳），捕获不经 fatal 路径的死锁与中断风暴。fatal、看门狗与 CPU lockup 共用持久崩溃计数：连续 3 次异常进入 Bootloader 避免无限重启（过早崩溃在第 4 次直接断电），稳定运行 60 秒自动清零。两侧均生效。
- **跨半软关机与旋钮唤醒**：基础层跨半 Combo 可令两侧同时进入 System OFF，每半断电前会白色双闪确认（未闪即未收到关机指令）；按下各自旋钮即可唤醒（旋钮独占一列且按压较重，并刻意避开 Combo 列防止误唤醒）。*当前仅分体直连模式支持，适配器构建尚未启用。*
- **左半醒态功耗自适应（`cornix_left`）**：左半作为 BLE Central 无法靠从机 latency 跳过连接事件。打字态采用与 15 ms 主机 HID 错相的 `13.75 ms / latency 2`（41.25 ms 强制同步满足无晶振 RC 时钟漂移预算）；停手 30 秒后，`cornix_link_power.c` 经由“先清零 latency、确认右半全勤监听后再拉长间隔”的两步状态机平滑切至 `43.75 ms / latency 0`（带 1 秒看门狗与指数退避重试，绝不滞留中间态）。同时仅在分体链路上动态调节发射功率（`-4 / 0 / +4 / +8 dBm`，250 ms 监测收包新鲜度与失步计数，遇遮挡立即拉回 `+8 dBm`；主机链路、广播、扫描与右半恒定 `+8 dBm`）。右半将打字态参数视为活跃状态，单用左手长时间输入也不会触发右半自动关机。

## macOS 状态与诊断工具（`cornix`）

macOS 系统电量仅显示左半。`tools/cornix.swift` 是一个单文件命令行工具，可一次从左半的诊断服务读取两半电量与充电状态、两侧固件版本一致性、主机/分体链路指标，以及两半的崩溃日志（适用于无适配器直连模式，首次运行需授权终端蓝牙权限）。

```bash
swiftc -O tools/cornix.swift -o /opt/homebrew/bin/cornix
cornix           # 查看状态（示例见下）
cornix --json    # 以 JSON 格式输出
```

```text
Firmware  v4.1  (match)
Left      92%     4133 mV   up 11m13s
Right     95%     4159 mV   up 10m35s  charging
Host      BLE 0   15 ms     lat 22  RSSI -61 dBm   recoveries 0
Split     active  13.75 ms  lat 2   RSSI -68 dBm   recoveries 1  drops 1  TX +8 dBm
Crashes   none
```

`Host` 为左半至 Mac 的链路，`Split` 为左右半之间的分体链路。右半数据由左半经分体链路拉取，快照过期时会自动等待最多 3 秒刷新。支持 `--name`（设备名，默认 `Cornix`）与 `--timeout`（超时秒数，默认 `8`）。

**崩溃日志**：每次异常重启（fatal、看门狗、CPU lockup）都会向该半专属 Flash 页追加一条记录，刷写固件不会清除，最多保留 128 条（写满后循环覆盖）。`cornix` 会列出近期记录（左半最多 15 条，右半最多 6 条）：

```text
Crashes   left 2  right 0
  left  #1 fatal  KERNEL_OOPS  pc=0x0001a2b4 lr=0x0001a1f9  fw 87bfb241  streak 1
  left  #2 watchdog  reset_cause=0x00000010  fw 87bfb241  streak 1
```

其中 `fw` 为对应固件的 commit。若需将 `pc`/`lr` 定位到源码行，在本地编译该 commit 后执行：

```bash
docker run --rm -v "$PWD/.build/zmk-docker:/work" zmkfirmware/zmk-build-arm:stable bash -c \
  '/opt/zephyr-sdk-*/arm-zephyr-eabi/bin/arm-zephyr-eabi-addr2line -fpe /work/zmk/app/build/cornix-left/zephyr/zmk.elf 0x0001a2b4'
```

工具实现参考了 [Mighty Mitts](https://github.com/codyd51/Mighty-Mitts)（MIT）。

## 开发板与扩展板

| 类型 | 名称 | 说明 |
| --- | --- | --- |
| 开发板 | `cornix_left` | 左半（主设备），用于无适配器分体直连 |
| 开发板 | `cornix_right` | 右半（从设备），通用 |
| 开发板 | `cornix_ph_left` | 左半（从设备），用于搭配适配器 |
| 扩展板 | `cornix_indicator` | RGB 状态指示、BLE 断链自愈、停机自恢复与功耗自适应 |
| 扩展板 | `cornix_dongle_adapter` | 适配器通用矩阵与蓝牙配置 |
| 扩展板 | `cornix_dongle_eyelash` | 适配器屏幕示例扩展板（主板设备树已含 `zephyr,display` 时可省略） |

## 构建与刷写

### 方式一：Fork 仓库 + GitHub Actions（推荐）

适合只需自定义键位的用户，无需配置本地编译环境：

1. **Fork 本仓库**至个人 GitHub 账户。
2. 编辑 `config/cornix.keymap`（或使用 [ZMK Keymap Editor](https://nickcoutsos.github.io/keymap-editor/) 可视化修改并替换），随后运行 `python3 draw/gen_keymap.py` 同步键位图与注释表（CI 会校验同步）。
3. 推送到 GitHub，等待 **Actions** 自动构建完成后，在对应运行记录的 **Artifacts** 中下载 `.uf2` 固件。

### 方式二：本地 Docker 构建

本仓库内置了封装脚本，会自动按 `config/west.yml` 锁定的 ZMK 版本构建并将 `.uf2` 输出至 `firmware/`（macOS 下自动拉起 OrbStack / Docker Desktop）：

```bash
./build-docker.sh [all|left|right|ph_left|reset]
```

> 若已在本地维护独立的 ZMK 环境而不希望修改 `west.yml`，也可在 `.west/config` 的 `[build]` 段添加 `-DZMK_EXTRA_MODULES=/path/to/zmk-keyboard-cornix`，随后通过 `west build -b cornix_left -- -DSHIELD=cornix_indicator -DZMK_CONFIG=/path/to/zmk-keyboard-cornix/config` 构建。

### 方式三：集成到已有 ZMK 配置

若基于官方 [unified-zmk-config-template](https://github.com/zmkfirmware/unified-zmk-config-template) 自行维护配置，在 `config/west.yml` 中引入本仓库（使用适配器屏幕时一并引入 `zmk-dongle-display`）：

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
    # 请与本仓库 config/west.yml 锁定同一 ZMK commit：
    # cornix_indicator 链接了部分 ZMK 内部符号。
    revision: <与本仓库 config/west.yml 一致的 ZMK SHA>
    import: app/west.yml
  - name: zmk-keyboard-cornix
    remote: cornix-shield
    revision: main
  - name: zmk-dongle-display        # 仅适配器屏幕需要
    remote: englmaxi
    revision: main
```

随后运行 `west update`，并在 `build.yaml` 中按需选择目标（默认包含 `cornix_indicator`，不需要指示灯与自恢复可移除该行）：

```yaml
include:
  # 无适配器直连（推荐）：cornix_left + cornix_right + cornix_settings_reset
  - board: cornix_left
    shield: cornix_indicator
    artifact-name: cornix_left

  - board: cornix_right
    shield: cornix_indicator
    artifact-name: cornix_right

  # 左右半闪存分区一致，共用同一份重置固件
  - board: cornix_left
    shield: settings_reset
    artifact-name: cornix_settings_reset

  # 适配器方案（可选）：cornix_dongle + cornix_left_for_dongle + cornix_right + cornix_settings_reset
  # 如使用自定义屏幕，可将 cornix_dongle_eyelash 替换为自定义显示扩展板（板载已有 zephyr,display 则直接省去）
  - board: nice_nano/nrf52840/zmk
    shield: cornix_dongle_adapter cornix_dongle_eyelash dongle_display
    snippet: nrf52840-nosd
    artifact-name: cornix_dongle

  - board: cornix_ph_left
    shield: cornix_indicator
    artifact-name: cornix_left_for_dongle
```

### 刷写与闪存恢复

- **常规刷写**：双击各半复位键进入 UF2 Bootloader，将对应的 `.uf2` 拖入挂载磁盘即可。
- **首次刷入或重新配对**：先向左右两半刷入同一份 `cornix_settings_reset.uf2`，再分别刷入左右固件，最后同时复位两侧完成配对。
- **闪存布局说明**：自 v2.3 起，所有开发板默认使用无 SoftDevice 分区，可直接刷入 `zmk.uf2`。若将本固件刷入适配器后导致原厂依赖 SoftDevice 的固件无法启动，有两种解决途径：
  1. **恢复 SoftDevice（推荐）**：刷入 `bootloader/` 目录下的恢复包（适配 nice!nano v2 及多数 nRF52840 开发板，详见 [bootloader/README.md](./bootloader/README.md)；其他开发板可参考 [Adafruit_nRF52_Bootloader 构建](https://github.com/hitsmaxft/Adafruit_nRF52_Bootloader/actions/runs/18398554358)）。
  2. **无 SD 构建**：在原配置构建时加入 `nrf52840-nosd` snippet，使 ZMK 忽略 SoftDevice 分区。
- **回滚原厂固件**：如需恢复出厂 RMK 固件，请刷入厂商提供的原始 `.uf2`（本仓库不附带）。

## 硬件简介与致谢

**Cornix**（Jezail Funder）是一款受 Corne 启发的低矮分体人体工学键盘，采用 CNC 铝合金机身与 3×6 列交错布局（配 6 颗拇指键），内置 10° / 18° / 25° 硬件可调帐篷支架、Kailh Choc V2 热插拔轴座，支持 USB-C 与蓝牙双模连接。

原厂固件基于 [RMK](https://rmk.rs/)，感谢上游社区与所有贡献者。
