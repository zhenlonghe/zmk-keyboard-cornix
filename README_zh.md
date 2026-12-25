# ZMK Keyboard Cornix

[English](./README.md) | **中文**

Cornix 分体式人体工学键盘的社区 ZMK 固件，提供完整的分体角色配置、电池电源管理，以及符合 ZMK 分体式指南的蓝牙主/从设置。

## 功能特性

- **50 键完整布局**（`LAYOUT_50`），5 个层（Base / Number / Symbol / Nav / FN），支持 home-row mods、layer-tap，以及 `0 ms` 零延迟按下触发 + 释放后死区防回弹双击的按键去抖。
- **EC11 旋钮编码器** 支持（基础层左旋钮音量，右旋钮外接显示器亮度）。
- **无 SoftDevice 闪存布局** —— 可直接刷入 `zmk.uf2`，无需恢复 SoftDevice（自 v2.3）。
- **多种适配器方案**，通过 `cornix_dongle_adapter` 扩展板，并附带示例显示扩展板。
- **Zephyr 4.1 + LVGL 9** 工具链（自 v2.7）。
- **RGB LED 指示扩展板**（`cornix_indicator`）用于电池 / 连接状态（自动熄灭并切断 LED 供电，额外功耗很小）。
- **左右半均衡长续航**（`cornix_left`）—— 分体打字时序错相运行于 `13.75 ms / latency 2`，空闲 30 秒后通过防断连两步切换拉长至 `43.75 ms / latency 0`，并配合仅针对分体链路的动态发射功率（`-4` 至 `+8 dBm`，250 ms 丢包/遮挡快守门）。
- **可靠性与自恢复**（详见下文）：
  - 两段式 BLE 断链自愈 —— 单侧或双侧断链 5s / 15s / 25s 先执行无损扫描/广播软自愈，双断链满 30 秒仍未恢复再冷重启兜底，仅在近期有按键活动时触发。
  - 固件停机自恢复 —— fatal 错误改为冷重启，并有 30 秒硬件看门狗与崩溃循环保护。
  - 软关机 combo + 单键唤醒 —— 按跨半 combo 关机，按下各半旋钮唤醒。
- **Combo 组合键**：基础层的复制 / 粘贴，以及软关机 combo。

## 键位图

![Cornix 键位图](draw/cornix_keymap.svg)

由 `python3 draw/gen_keymap.py` 从 `config/cornix.keymap` 生成，同时输出可在 draw.io 中编辑的 `draw/cornix_keymap.drawio.xml`，并重排键位文件里的框线键位注释表。修改键位后请重新运行；提交的图或注释表过期时 CI 会失败。

指示灯含义如下（详见 [RGB 状态指示](#rgb-状态指示)）：

![Cornix 指示灯示意图](draw/cornix_led_indicator.svg)

### Herdr / Agent 控制键（Codex Micro 风格）

FN 层左手是一组 [Herdr](https://herdr.dev) 控制键，按一下就跳到某个 coding agent，效果类似 Codex Micro 的 Agent 键。固件只发 `⌃⌥` 组合键，动作全部由 Herdr 的 keybinding 完成，因此不增加固件代码、灯光通信和功耗。

| FN + 键（左手） | 发送 | Herdr 动作 |
|---|---|---|
| ⇪、A、S、D、F、G | `⌃⌥1` … `⌃⌥6` | `focus_agent` → Agent 1–6 |
| Shift | `⌃⌥A` | 插件 `focus-attention.next`：跳到最需要你的 Agent（blocked > done > idle） |
| Z / X | `⌃⌥P` / `⌃⌥N` | `previous_agent` / `next_agent` |
| C | `⌃⌥O` | `open_notification_target` |
| V | `⌃⌥L` | `last_pane` |
| B | `⌃⌥Z` | `zoom` |
| 左旋钮 | `⌃⌥J` / `⌃⌥K` | `next_workspace` / `previous_workspace`，对应 Codex Micro 的 dial |

主机侧在 `~/.config/herdr/config.toml` 中配置（先 `herdr plugin install kuwa72/herdr-focus-attention` 装插件，改完 `herdr config check` 校验、`herdr server reload-config` 热加载）：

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

`⌃⌥` 前缀整体留给 Herdr，其他层不要再用。

## 开发板和扩展板介绍

本仓库包含用于 Cornix 分体式键盘的 ZMK 固件配置。以下是该项目中可用的不同开发板和扩展板的说明：

### 开发板

该项目包含三个主要的开发板定义：

- **`cornix_left`**: Cornix 分体式键盘的左半部分，用于在不使用适配器配置的情况下构建固件。
- **`cornix_right`**: Cornix 分体式键盘的右半部分，用于分体式键盘设置中的从设备侧。
- **`cornix_ph_left`**: 左半部分的替代开发板配置，专门设计用于适配器设置。

### 扩展板

该项目包含几个提供额外功能的专用扩展板：

- **`cornix_dongle_adapter`**: 为适配器配置提供矩阵和蓝牙功能的通用功能。在使用带有自定义适配器的 Cornix 时需要此扩展板。
- **`cornix_dongle_eyelash`**: 用于为适配器板设置显示设备的示例扩展板。当板子本身没有在设备树中包含 `zephyr,display` 时使用此扩展板。
- **`cornix_indicator`**: 启用 RGB LED 指示灯以显示电池状态和连接状态的扩展板。空闲时会切断 LED 供电，额外功耗不大。

---

这个社区固件已在使用 ZMK 的 Cornix 上进行了测试，并提供完整的分体角色配置、电池电源管理和蓝牙主/从设置，符合 ZMK 分体式指南

## 警告：设备损坏恢复

原始 Cornix 使用没有 SoftDevice 的闪存布局
因此在项目中，所有开发板默认使用无 SD 布局

如果你将固件刷入适配器并发现它无法与原始固件配合工作
你有两种解决方案

1. （推荐）在 bootloader 目录下刷入 sd 恢复 uf2 文件（适用于 nice nano 2，但我认为它适用于大多数 nrf52840 设备）其他开发板 https://github.com/hitsmaxft/Adafruit_nRF52_Bootloader/actions/runs/18398554358
2. 使用代码片段 'nrf52840-nosd' 构建你的固件，使 zmk 忽略软设备

## TODO 列表

- [x] 48 键布局 + 2 个编码器，自 v2.0
- [x] ec11 编码器，自 v2.2
- [x] 无 SD 镜像，自 v2.3
- [x] 支持各种适配器
- [x] 升级到 zephyr4.1 和 lvgl9，自 v2.7（已启用 `dongle_display`，`dongle_screen` 仍禁用）
- [x] RGB 状态指示（电池 / 充电 / 连接 / 大写锁定）
- [x] BLE 双断链快速恢复兜底
- [x] 固件停机自恢复（fatal 错误冷重启 + 硬件看门狗）
- [x] 软关机 combo + 单键唤醒
- [ ] 适配器构建的软关机与 combo（目前仅分体直连支持）

## 可靠性与自恢复

这些功能用于加固无线体验，应对偶发的 BLE 卡死和固件停机。设计文档见 `docs/superpowers/specs/`。

- **两段式 BLE 断链自愈** —— 第一阶段在用户活跃期间若分体链路或主机链路断开未恢复，于 5s、15s、25s 执行无损软自愈（仅重置卡住的分体扫描或重新拉起主机广播，不断另一条正常链路、不重启芯片；最多 3 次，主动关闭右半或主机休眠时保持安静）。第二阶段保留双断链 30 秒冷重启兜底：仅在两条链路都曾连上且同时断满 30 秒仍未恢复时执行一次冷重启，任一链路恢复即取消，USB 工作或睡眠时不会触发。右半在未连接时也会每 30 秒重试一次广播。
- **不向主机请求连接参数**（`cornix_left`）—— macOS 27 每次连接都会拒绝 ZMK 的请求，而 Zephyr 4.1 被拒后会残留控制器状态，之后在打字中途断链（[上游已修](https://github.com/zephyrproject-rtos/zephyr/commit/3e297898e5)，ZMK 的 Zephyr 分支尚未合入）。因此左半不再请求，直接使用主机给定的参数。
- **固件停机自恢复** —— Zephyr 默认 fatal 处理是永久死机；本项目将其覆盖为 `LOG_PANIC()` + 冷重启。另有 30 秒的 nRF52840 硬件看门狗（由指示灯工作循环喂狗），捕获不经过 fatal 路径的死锁和中断风暴。fatal、看门狗和 CPU lockup 共用 retained 崩溃计数：连续 3 次失败后进入 bootloader，不再无限重启（早到无法进行该检查的崩溃在第 4 次直接断电）；稳定运行 60 秒后自动清零。两侧均生效。
- **软关机 + 单键唤醒** —— 基础层的跨半 combo 将两侧关机进入 System OFF；按下每半的旋钮将其唤醒（旋钮开关独占一列矩阵且按压较紧，不易误唤醒）。启用指示灯扩展板时，每半断电前会白色双闪确认——哪一半没闪，说明它没收到关机命令。唤醒列刻意避开 combo 所在列，避免仍被按住的 combo 键在关机瞬间立即重新唤醒。注意：软关机 / combo 目前仅分体直连支持，适配器构建尚未定义。
- **左半主控醒态功耗自适应**（`cornix_left`）—— 左半作为 BLE central 无法用从机 latency 跳过分体连接事件。打字态采用与主机 15 ms HID 错相的 `13.75 ms / latency 2`（`41.25 ms` 强制同步满足 RC 低速时钟漂移预算）；停手 30 秒进入 IDLE 后，`cornix_link_power.c` 通过“先将 latency 清零、确认右半 6/6 全勤监听后再拉长间隔”的两步状态机切至 `43.75 ms / latency 0`（带 1 秒超时看门狗与指数退避持续重试，绝不卡在中间态或慢速态），同时仅在分体链路上于 `-4 / 0 / +4 / +8 dBm` 间调节发射功率（降功率后以 250 ms 直接采样控制器收包新鲜度与失步计数，遮挡丢包立即回升 `+8 dBm`；主机链路、广播、扫描及右半始终固定 `+8 dBm`）。右半把打字态参数视为有活动，只用左手打字 20 分钟时不会再自行关机。

### RGB 状态指示

Cornix 每半有 2 颗可寻址 LED——**内侧**与**外侧**各一颗。`cornix_indicator` 扩展板将其用作状态指示灯，复现原始 RMK 固件的表意。在每半的构建目标中加入 `cornix_indicator` 扩展板即可启用。

所有指示均平滑淡入淡出，连接类动画最多 60 秒后自动熄灭。两颗 LED 全灭时扩展板会切断 LED 供电轨，因此键盘进入稳定状态后 LED 几乎全程断电；深睡与软关机时供电轨强制关闭（软关机断电前两颗灯会先白色双闪，作为关机确认）。相比无 LED 构建仍有少量额外功耗（状态轮询、短暂动画），但不存在 LED 常亮耗电。

**内侧 LED——电池与充电（两半相同），左半额外承担分体链路指示。** 优先级：充电 > 低电量 > 分体链路。

| 状态 | 灯效 |
| --- | --- |
| 充电中 | 绿色呼吸 |
| 充满（仍插电） | 绿色常亮 3 秒后熄灭。判定方式：电池电压在 4.2 V 附近稳定 30 分钟（充电器的恒压阶段）；插电时已 ≥95% 则直接视为充满 |
| 低电量（≤20% 且未充电） | 珊瑚色双闪 5 秒，每 5 分钟提醒一次 |
| 右半失联（仅左半） | 蓝色呼吸，最长 60 秒后熄灭 |
| 右半（重新）连上（仅左半） | 蓝色柔和双闪后熄灭 |

**外侧 LED——左半（central），面向主机。** 连接双闪优先于广播动画；两者都不活跃时显示大写锁定。

| 状态 | 灯效 |
| --- | --- |
| 连上主机 / 切换 profile | 对应 profile 颜色柔和双闪后熄灭 |
| 广播中（profile 未连接） | profile 颜色呼吸，最长 60 秒后熄灭 |
| Caps Lock 开启 | 琥珀色常亮（开启期间持续） |

Profile 0–4 颜色依次为：蓝宝石、绿、紫、红、粉。默认设备（profile 0）为蓝宝石色，唤醒重连时各灯均为蓝色系。

**外侧 LED——右半（peripheral）。**

| 状态 | 灯效 |
| --- | --- |
| 已连上左半 | 蓝色柔和双闪后熄灭 |
| 寻找左半中 | 蓝色呼吸，最长 60 秒后熄灭 |

两半的内侧 LED 各自显示本半电池状态。

### 在 macOS 上查看键盘状态（`cornix`）

macOS 只显示左半电量。`tools/cornix.swift` 是一个小工具，一次从左半的诊断服务读出全部信息：两半电量与充电状态、两侧固件是否一致、分体与主机链路状态，以及两半的崩溃记录。适用于无 dongle 布局，键盘需已连接这台 Mac。

```bash
swiftc -O tools/cornix.swift -o /opt/homebrew/bin/cornix
cornix           # 状态（见下）
cornix --json    # 同上，JSON 格式
```

```
Firmware  v4.1  (match)
Left      92%     4133 mV   up 11m13s
Right     95%     4159 mV   up 10m35s  charging
Host      BLE 0   15 ms     lat 22  RSSI -61 dBm   recoveries 0
Split     active  13.75 ms  lat 2   RSSI -68 dBm   recoveries 1  drops 1  TX +8 dBm
Crashes   none
```

`Host` 是左半到 Mac 的链路，`Split` 是左半到右半的链路。

右半数据来自左半经分体链路拉取的快照；快照过期时 `cornix` 会最多等 3 秒拿新数据。`--name` 按设备名匹配（默认 `Cornix`），`--timeout` 为等待秒数（默认 8）。首次运行会请求终端的蓝牙权限。

**崩溃日志。** 每次恢复重启（fatal 错误、看门狗、CPU lockup）都会在该半的专用 flash 页追加一条记录，刷新固件不会清掉，最多保留 128 条（写满后在下一次崩溃时清空重写）。`cornix` 列出两半最近的记录（左半最多 15 条，右半最多 6 条）：

```
Crashes   left 2  right 0
  left  #1 fatal  KERNEL_OOPS  pc=0x0001a2b4 lr=0x0001a1f9  fw 87bfb241  streak 1
  left  #2 watchdog  reset_cause=0x00000010  fw 87bfb241  streak 1
```

`fw` 是该固件的 commit。要把 `pc`/`lr` 换算成源码行，在本地编译那个 commit 后执行：

```bash
docker run --rm -v "$PWD/.build/zmk-docker:/work" zmkfirmware/zmk-build-arm:stable bash -c \
  '/opt/zephyr-sdk-*/arm-zephyr-eabi/bin/arm-zephyr-eabi-addr2line -fpe /work/zmk/app/build/cornix-left/zephyr/zmk.elf 0x0001a2b4'
```

参考了 [Mighty Mitts](https://github.com/codyd51/Mighty-Mitts)（MIT）。

## 支持的硬件：Cornix 分体式键盘

Cornix 分体式帐篷式低轮廓人体工学键盘 (Jezail 资助者)

Cornix 是一款受 Corne 启发的分体式人体工学键盘，具有紧凑的 3×6 列交错布局和六个拇指集群键（每半边三个）。它提供 10°、18° 和 25° 的可调帐篷角度，允许用户减少手腕压力并找到自定义的人体工学对齐

- **分体式、列交错布局** (3×6 + 拇指集群布局)。
- **可调帐篷支撑** 10°、18°、25°（基于硬件，无需固件黑科技）。
- **Kailh Choc V2 热插拔插座** 并支持 LAK 或 LCK 低轮廓键帽。
- **双模连接**：有线 USB-C 或蓝牙无线（左半边为主设备）。
- **固件**：完全支持 VIAL 进行键位图和层自定义，原始固件为 RMK。
- 高端 **CNC 加工铝制底盘**、定制减震泡沫和便携存储袋。

> 该项目所有者也是 RMK 贡献者，请支持 RMK https://rmk.rs/

## --Bootloader 恢复说明--

-- 原始 RMK 固件移除了 SoftDevice，因此在刷入 `zmk.uf2` 之前，您需要先恢复 SoftDevice。具体步骤请参见 [bootloader/README.md](./bootloader/README.md)。 --

自 v2.3 此板的闪存分区已更新，移除了 SD（将 SD 分区大小从 150K 减少到 4K），因此您可以直接刷入固件。

> 您可能需要通过早期版本的 reset.uf2 重置固件

> 如需回滚到原厂 RMK 固件，请刷入厂商提供的原始 `.uf2`（本仓库不附带）。

## 🔰 简单方法：克隆此仓库并使用 GitHub Actions 构建

如果您是 ZMK 新手，不想处理 `west.yml` 或模块管理，您可以直接使用此仓库来自定义固件。

### 步骤

1. **Fork 或克隆此仓库**
   - 点击右上角的 **Fork** 将此仓库复制到您的 GitHub 账户，或
   - 本地运行 `git clone`。

   > 推荐 Fork，因为 GitHub Actions 会自动构建您的固件。

2. **编辑您的键位图**
   - 在 `config/cornix.keymap` 中找到键位图文件（或您想要自定义的任何 `.keymap` 文件）。
   - 您可以直接编辑，或使用 [ZMK 键位图编辑器](https://nickcoutsos.github.io/keymap-editor/)：
     - 打开编辑器并加载您的 `.keymap` 文件。
     - 使用可视化编辑器进行更改。
     - 下载更新后的文件并替换仓库中的文件。
     - 提交并推送到 GitHub。

3. **使用 GitHub Actions 构建**
   - 推送后，GitHub Actions 将自动运行构建。
   - 工作流完成后，转到 **Actions → 您的最新运行 → Artifacts** 并下载固件 (`.uf2`) 文件。

4. **刷入您的键盘**
   - 将您的板子置于 UF2 引导加载程序模式（通常通过双击复位按钮）。
   - 将 `.uf2` 文件拖放到挂载的驱动器上。

### 适用于谁？

- ZMK 新手
- 只想自定义键位图的用户
- 不需要修改驱动程序或硬件定义的任何人

## 如何从头开始构建 Cornix ZMK 固件

本节将指导您使用官方 ZMK 固件开发流程从头开始构建 Cornix ZMK 固件。

### 先决条件

开始之前，请确保您具备以下条件：
- GitHub 账户
- 系统上安装了 Git
- Git 和 GitHub 的基本理解
- 您的 Cornix 键盘 PCB 已准备就绪

### 第 1 步：初始化 ZMK 配置仓库

1. **使用官方 ZMK 配置模板创建新仓库**：
   - 访问：https://github.com/zmkfirmware/unified-zmk-config-template
   - 点击"使用此模板" → "创建新仓库"
   - 命名您的仓库（例如 `cornix-zmk-config`）
   - 选择"公共"或"私有"作为首选
   - 点击"创建仓库"

2. **在本地克隆您的新仓库**：
   ```bash
   git clone https://github.com/YOUR_USERNAME/YOUR_REPO_NAME.git
   cd YOUR_REPO_NAME
   ```

3. **初始化 ZMK 开发环境**：
   ```bash
   west init -l config/
   west update
   west zephyr-export
   ```

> **重要**：在继续之前，您应该彻底阅读 ZMK 文档，因为 ZMK 固件开发有一个学习曲线。
> - ZMK 自定义指南：https://zmk.dev/docs/customization
> - ZMK 配置：https://zmk.dev/docs/user-setup

### 第 2 步：将 Cornix 扩展板添加到您的项目

初始化您的 zmk-config 仓库后，请按照下一节中的步骤集成 Cornix 扩展板。

## 如何将 Cornix 扩展板添加到现有 ZMK 项目

对于具有现有 zmk-config 的用户，应通过 west.yml 添加此仓库依赖并通过 west update 拉取最新版本：

### 1. 修改 west.yml

编辑 `config/west.yml` 文件，在 `manifest/remotes` 部分添加：

```yaml
remotes:
  - name: zmkfirmware
    url-base: https://github.com/zmkfirmware
  - name: cornix-shield
    url-base: https://github.com/zhenlonghe
```

在 `manifest/projects` 部分添加：

```yaml
projects:
  - name: zmk
    remote: zmkfirmware
    # 与本仓库 config/west.yml 锁定同一个 ZMK 版本：
    # cornix_indicator 扩展板链接了 ZMK 内部符号。
    revision: <zmk SHA from zmk-keyboard-cornix/config/west.yml>
    import: app/west.yml
  - name: zmk-keyboard-cornix
    remote: cornix-shield
    revision: main
```

### 2. 更新依赖

```bash
west update
```

### 3. 配置构建

编辑 `build.yaml` 文件，添加：

> [!NOTE]
> 1. 如果您使用（默认）无适配器的 cornix，请选择 "cornix_left"、"cornix_right" 和 "cornix_settings_reset"（左右两半闪存分区一致，共用同一份 reset 固件）。
> 2. 如果您将 cornix 与适配器一起使用，请选择 "cornix_dongle"、"cornix_left_for_dongle"、"cornix_right" 和 "cornix_settings_reset"。
> 3. 默认包含 `cornix_indicator` 扩展板以启用 RGB 状态指示、BLE 双断链兜底和停机自恢复（动画自动超时并切断 LED 供电，额外功耗很小；如不需要可删去该行）。

```yaml
include:
  # 使用带适配器的 cornix
  - board: nice_nano/nrf52840/zmk
    shield: cornix_dongle_adapter cornix_dongle_eyelash dongle_display
    snippet: nrf52840-nosd
    artifact-name: cornix_dongle

  - board: cornix_ph_left
    shield: cornix_indicator
    artifact-name: cornix_left_for_dongle

  # 使用不带适配器的 cornix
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

### 4. 构建固件

使用您喜欢的方法构建

- 自 2.3 版本以来无需恢复 SD
- 在 cornix 的两侧刷入 `cornix_settings_reset.uf2`
- 刷入左、右 uf2 文件
- 同时重置两侧

### 5. 刷入固件

将生成的 `.uf2` 文件刷入相应的微控制器：
- 左半部分：`build/left/zephyr/zmk.uf2`
- 右半部分：`build/right/zephyr/zmk.uf2`

## 自定义适配器用户的适配器扩展板

对于想要创建自己自定义适配器配置的用户，此仓库提供了一个适配器扩展板。Cornix 适配器的完整配置可以使用多个扩展板：

1. **`cornix_dongle_adapter`** - 这是矩阵和蓝牙功能的通用扩展板
2. **`dongle_display`** - 适配器屏幕的显示模块（或另一个显示项目）
3. **`cornix_dongle_eyelash`** - 为板子设置显示设备的示例扩展板（如果板子在设备树中已经有 `zephyr,display`，则不需要此显示覆盖扩展板）

`build.yaml` 文件中的配置显示了如何将这些扩展板用于 eyelash 适配器：

```yaml
include:
  # 使用带适配器的 cornix
  - board: nice_nano/nrf52840/zmk
    shield: cornix_dongle_adapter cornix_dongle_eyelash dongle_display
    snippet: nrf52840-nosd
    artifact-name: cornix_dongle
```

要为显示部分创建自定义扩展板：
1. `dongle_display` 模块是一个包含显示小部件的模块，作为项目依赖项通过 west 或本地包含
2. 如果您需要为显示硬件创建自定义扩展板，您可以创建一个提供适当显示配置的新扩展板。此处显示 `cornix_dongle_eyelash` 作为示例
3. 如果您的板子在设备树中已经有 `zephyr,display`，您可以省略 `cornix_dongle_eyelash` 扩展板
4. 在构建配置中包含您的自定义扩展板

对于自定义适配器屏幕，在 build.yaml 中添加一个目标，用您自己的显示扩展板（此处为 `my_dongle_display`）替换 `cornix_dongle_eyelash`：

```yaml
- board: nice_nano/nrf52840/zmk
  shield: cornix_dongle_adapter my_dongle_display dongle_display
  snippet: nrf52840-nosd
  artifact-name: my_cornix_dongle
```

要为您的显示创建自定义扩展板：
1. 使用 `cornix_dongle_adapter` 作为矩阵和蓝牙功能的基础扩展板
2. 在 `build.yaml` 文件中添加您的自定义扩展板，使用适当的板子和配置
3. 使用 `cornix_dongle_eyelash` 作为示例并修改显示部分以匹配您的自定义板子
4. 您可以将 `cornix_dongle_eyelash` 复制到您项目中的 `boards/shield/` 目录，并使用相同的名称或重命名为新扩展板

`west.yml` 中还需加入 `zmk-dongle-display` 模块，它提供 `dongle_display` 扩展板：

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
    # 与本仓库 config/west.yml 锁定同一个 ZMK 版本：
    # cornix_indicator 扩展板链接了 ZMK 内部符号。
    revision: <zmk SHA from zmk-keyboard-cornix/config/west.yml>
    import: app/west.yml
  - name: zmk-keyboard-cornix
    remote: cornix-shield
    revision: main
  - name: zmk-dongle-display
    remote: englmaxi
    revision: main
```

## 本地构建此项目（不使用 west.yaml 依赖）

如果您更喜欢在不将此添加为 west.yaml 依赖的情况下本地构建此项目，您可以使用 ZMK_EXTRA_MODULES cmake 参数。

### 先决条件

1. 有一个工作的 ZMK 开发环境
2. 将此仓库克隆到本地目录

### 构建步骤

1. **克隆此仓库**：
   ```bash
   git clone https://github.com/zhenlonghe/zmk-keyboard-cornix.git
   ```

2. **使用额外模块配置您的 ZMK 构建**：

   编辑您的 `.west/config` 文件并在 `[build]` 部分下添加 cmake 参数：

   ```ini
   [build]
   cmake-args = -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DZMK_EXTRA_MODULES=/full/absolute/path/to/zmk-keyboard-cornix
   ```

   将 `/full/absolute/path/to/zmk-keyboard-cornix` 替换为您克隆此仓库的实际绝对路径。

3. **构建固件**（需通过 `-DZMK_CONFIG` 指定键位目录，也可直接使用仓库内的 `./build-docker.sh [all|left|right|ph_left|reset]`）：
   ```bash
   west build -b cornix_left -- -DSHIELD=cornix_indicator -DZMK_CONFIG=/full/absolute/path/to/zmk-keyboard-cornix/config
   west build -b cornix_right -- -DSHIELD=cornix_indicator -DZMK_CONFIG=/full/absolute/path/to/zmk-keyboard-cornix/config
   ```

此方法允许您使用 Cornix 扩展板而不修改您现有 ZMK 配置的 west.yaml 文件。
