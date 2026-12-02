// cornix-battery — 在 macOS 上读取 Cornix 左右两半的电量。
//
// 构建：swiftc -O tools/cornix-battery.swift -o /opt/homebrew/bin/cornix-battery
// 用法：cornix-battery [--name Cornix] [--json] [--fw] [--crashes] [--timeout 5]
//
// 原理：cornix_left 作为 central 开启了 CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_PROXY，
// 对主机同时暴露两个 Battery Service (0x180F)：
//   - Zephyr 自带的 BAS：central（左半）电量，Battery Level 特征值没有 CUD 描述符；
//   - ZMK 的代理 BAS：每个外设一个 Battery Level，带 CUD 描述符 "Peripheral N"。
// 按 CUD 区分左右，而不是依赖读取回调的先后顺序。
// macOS 系统设置只显示第一个电量，这就是需要本工具的原因。
// --fw 额外读取 Device Information Service 的 Firmware Revision (0x2A26)，
// 即构建时的 git describe（见 boards/jzf/cornix/pre_dt_board.cmake）；只有左半（central）可读。
// --crashes 改为读取左半的崩溃日志（boards/shields/cornix_indicator/cornix_crash_gatt.c），
// 每条记录对应一次 fatal / 看门狗 / lockup 恢复重启；记录格式见 cornix_recovery.h。
//
// 参考 Mighty Mitts (https://github.com/codyd51/Mighty-Mitts, MIT) 的 CoreBluetooth 读取思路，
// 精简为命令行工具，并以 CUD 描述符替代其按回调顺序猜测左右的做法。

import CoreBluetooth
import Foundation

let batteryServiceUUID = CBUUID(string: "180F")
let batteryLevelUUID = CBUUID(string: "2A19")
let userDescriptionUUID = CBUUID(string: CBUUIDCharacteristicUserDescriptionString)
let deviceInfoServiceUUID = CBUUID(string: "180A")
let firmwareRevisionUUID = CBUUID(string: "2A26")
// 与 cornix_crash_gatt.c 保持一致。
let crashServiceUUID = CBUUID(string: "7F70C18A-56C4-4BAE-85E2-124B362AEA0D")
let crashLogUUID = CBUUID(string: "F914C67C-BBB0-4248-B3A2-83F4452C9F8F")

struct Options {
    var name = "Cornix"
    var json = false
    var fw = false
    var crashes = false
    var timeout = 5.0
}

func fail(_ message: String) -> Never {
    FileHandle.standardError.write((message + "\n").data(using: .utf8)!)
    exit(1)
}

func parseOptions() -> Options {
    var opts = Options()
    var args = CommandLine.arguments.dropFirst()
    while let arg = args.popFirst() {
        switch arg {
        case "--name":
            guard let n = args.popFirst() else { fail("--name 需要参数") }
            opts.name = n
        case "--json": opts.json = true
        case "--fw": opts.fw = true
        case "--crashes": opts.crashes = true
        case "--timeout":
            guard let s = args.popFirst(), let t = Double(s), t > 0 else { fail("--timeout 需要正数秒") }
            opts.timeout = t
        default:
            print("Usage: cornix-battery [--name Cornix] [--json] [--fw] [--crashes] [--timeout 5]")
            exit(arg == "-h" || arg == "--help" ? 0 : 1)
        }
    }
    return opts
}

final class BatteryReader: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    let opts: Options
    var central: CBCentralManager!
    var peripheral: CBPeripheral?
    var pendingServices = 0
    var characteristics: [CBCharacteristic] = []
    var levels: [ObjectIdentifier: Int] = [:]
    var labels: [ObjectIdentifier: String] = [:]
    var firmware: String?

    init(_ opts: Options) {
        self.opts = opts
        super.init()
        central = CBCentralManager(delegate: self, queue: .main)
        DispatchQueue.main.asyncAfter(deadline: .now() + opts.timeout) { [self] in
            if opts.crashes {
                fail("超时：\(opts.timeout)s 内未读到崩溃日志。确认键盘已连接这台 Mac。")
            }
            fail("超时：\(opts.timeout)s 内未读到全部电量（已读 \(levels.count)/\(max(characteristics.count, 2))）。确认键盘已连接这台 Mac。")
        }
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn: break
        case .unauthorized: fail("没有蓝牙权限：系统设置 → 隐私与安全性 → 蓝牙，允许当前终端。")
        case .unknown, .resetting: return
        default: fail("蓝牙不可用（state=\(central.state.rawValue)）。")
        }

        // 键盘已由系统连接，不需要扫描；只在已连接、带电池服务的外设中按名字匹配。
        let connected = central.retrieveConnectedPeripherals(withServices: [batteryServiceUUID])
        guard let p = connected.first(where: { ($0.name ?? "").localizedCaseInsensitiveContains(opts.name) }) else {
            let names = connected.compactMap(\.name).joined(separator: ", ")
            fail("未找到已连接的 \"\(opts.name)\"。当前带电池服务的设备：\(names.isEmpty ? "无" : names)")
        }
        peripheral = p
        p.delegate = self
        // 系统层面已连接，但 app 仍需自己 connect 一次才能做 GATT 读取。
        central.connect(p)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        if opts.crashes {
            peripheral.discoverServices([crashServiceUUID])
            return
        }
        peripheral.discoverServices(opts.fw ? [batteryServiceUUID, deviceInfoServiceUUID] : [batteryServiceUUID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        fail("连接失败：\(error?.localizedDescription ?? "未知错误")")
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        if opts.crashes {
            guard error == nil, let svc = peripheral.services?.first(where: { $0.uuid == crashServiceUUID }) else {
                fail("未发现崩溃日志服务：左半固件太旧，或不是 cornix_left（central）固件。")
            }
            peripheral.discoverCharacteristics([crashLogUUID], for: svc)
            return
        }
        let services = (peripheral.services ?? []).filter { $0.uuid == batteryServiceUUID }
        guard error == nil, !services.isEmpty else { fail("未发现电池服务：\(error?.localizedDescription ?? "无 0x180F")") }
        pendingServices = services.count
        services.forEach { peripheral.discoverCharacteristics([batteryLevelUUID], for: $0) }
        if opts.fw {
            if let dis = peripheral.services?.first(where: { $0.uuid == deviceInfoServiceUUID }) {
                peripheral.discoverCharacteristics([firmwareRevisionUUID], for: dis)
            } else {
                firmware = "unknown"
            }
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        if service.uuid == crashServiceUUID {
            guard let c = service.characteristics?.first(where: { $0.uuid == crashLogUUID }) else {
                fail("崩溃日志服务中没有日志特征值。")
            }
            peripheral.readValue(for: c)
            return
        }
        if service.uuid == deviceInfoServiceUUID {
            if let c = service.characteristics?.first(where: { $0.uuid == firmwareRevisionUUID }) {
                peripheral.readValue(for: c)
            } else {
                firmware = "unknown"
                finishIfDone()
            }
            return
        }
        for c in service.characteristics ?? [] where c.uuid == batteryLevelUUID {
            characteristics.append(c)
            peripheral.discoverDescriptors(for: c)
            peripheral.readValue(for: c)
        }
        pendingServices -= 1
        finishIfDone()
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverDescriptorsFor c: CBCharacteristic, error: Error?) {
        if let cud = c.descriptors?.first(where: { $0.uuid == userDescriptionUUID }) {
            peripheral.readValue(for: cud)
        } else {
            labels[ObjectIdentifier(c)] = "central"
            finishIfDone()
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor d: CBDescriptor, error: Error?) {
        guard let c = d.characteristic else { return }
        let text = (d.value as? String) ?? (d.value as? Data).flatMap { String(data: $0, encoding: .utf8) }
        labels[ObjectIdentifier(c)] = text ?? "unknown"
        finishIfDone()
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor c: CBCharacteristic, error: Error?) {
        if c.uuid == crashLogUUID {
            guard error == nil, let data = c.value else { fail("读取崩溃日志失败：\(error?.localizedDescription ?? "空值")") }
            printCrashLog(data)
        }
        if c.uuid == firmwareRevisionUUID {
            firmware = c.value.flatMap { String(data: $0, encoding: .utf8) } ?? "unknown"
            finishIfDone()
            return
        }
        guard error == nil, let byte = c.value?.first else { fail("读取电量失败：\(error?.localizedDescription ?? "空值")") }
        levels[ObjectIdentifier(c)] = Int(byte)
        finishIfDone()
    }

    func finishIfDone() {
        let ids = characteristics.map(ObjectIdentifier.init)
        if pendingServices == 0 && ids.isEmpty { fail("电池服务中没有 Battery Level 特征值。") }
        guard pendingServices == 0, ids.allSatisfy({ levels[$0] != nil && labels[$0] != nil }),
              !opts.fw || firmware != nil else { return }

        // 无 dongle 布局：central = 左半，Peripheral 0 = 右半；其它布局（如 dongle）保留原始标签。
        var result = Dictionary(ids.map { (labels[$0]!, levels[$0]!) }, uniquingKeysWith: { a, _ in a })
        if Set(result.keys) == ["central", "Peripheral 0"] {
            result = ["left": result["central"]!, "right": result["Peripheral 0"]!]
        }
        let keys = result.keys.sorted { order($0) < order($1) }

        if opts.json {
            var object: [String: Any] = result
            if let firmware { object["firmware"] = firmware }
            let data = try! JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])
            print(String(data: data, encoding: .utf8)!)
        } else {
            let fw = firmware.map { "  fw \($0)" } ?? ""
            print(keys.map { "\($0) \(result[$0]!)%" }.joined(separator: "  ") + fw)
        }
        exit(0)
    }

    /// 解码 cornix_crash_log_read() 的输出：4 字节头 {version, record size, total u16 LE}，
    /// 之后是最近的若干条 32 字节记录（8 个小端 u32，字段见 cornix_recovery.h）。
    func printCrashLog(_ data: Data) -> Never {
        let bytes = [UInt8](data)
        guard bytes.count >= 4, bytes[0] == 1, bytes[1] == 32 else {
            fail("崩溃日志格式不认识（version=\(bytes.first ?? 0)），请更新 cornix-battery。")
        }
        let total = Int(bytes[2]) | Int(bytes[3]) << 8
        let count = (bytes.count - 4) / 32
        func word(_ record: Int, _ index: Int) -> UInt32 {
            let base = 4 + record * 32 + index * 4
            return (0..<4).reduce(UInt32(0)) { $0 | UInt32(bytes[base + $1]) << (8 * $1) }
        }
        let kinds: [UInt32: String] = [1: "fatal", 2: "watchdog", 3: "lockup"]
        let reasons: [UInt32: String] = [0: "CPU_EXCEPTION", 1: "SPURIOUS_IRQ", 2: "STACK_CHK_FAIL",
                                         3: "KERNEL_OOPS", 4: "KERNEL_PANIC"]
        let hex = { (v: UInt32) in String(format: "0x%08x", v) }
        var records: [[String: Any]] = []
        for i in 0..<count {
            let kind = kinds[word(i, 0) & 0xFF] ?? "unknown"
            var r: [String: Any] = ["index": total - count + i + 1, "kind": kind,
                                    "fw": String(format: "%08x", word(i, 1)), "crash_count": Int(word(i, 7))]
            if kind == "fatal" {
                r["reason"] = reasons[word(i, 2)] ?? "\(word(i, 2))"
                r["pc"] = hex(word(i, 3))
                r["lr"] = hex(word(i, 4))
                r["thread"] = hex(word(i, 5))
            } else {
                r["reset_cause"] = hex(word(i, 6))
            }
            records.append(r)
        }

        if opts.json {
            let object: [String: Any] = ["total": total, "records": records]
            let out = try! JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])
            print(String(data: out, encoding: .utf8)!)
        } else if total == 0 {
            print("左半无崩溃记录")
        } else {
            print("左半崩溃日志：共 \(total) 条\(count < total ? "，显示最近 \(count) 条" : "")")
            for r in records {
                var line = "#\(r["index"]!)  \(r["kind"]!)"
                if r["kind"] as? String == "fatal" {
                    line += "  \(r["reason"]!)  pc=\(r["pc"]!) lr=\(r["lr"]!) thread=\(r["thread"]!)"
                } else {
                    line += "  reset_cause=\(r["reset_cause"]!)"
                }
                line += "  fw=\(r["fw"]!)  连续第 \(r["crash_count"]!) 次"
                print(line)
            }
        }
        exit(0)
    }

    func order(_ key: String) -> String {
        ["left": "0", "central": "1", "right": "2"][key] ?? "3" + key
    }
}

let reader = BatteryReader(parseOptions())
dispatchMain()
