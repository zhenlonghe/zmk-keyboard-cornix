// cornix-battery — 在 macOS 上读取 Cornix 左右两半的电量。
//
// 构建：swiftc -O tools/cornix-battery.swift -o /opt/homebrew/bin/cornix-battery
// 用法：cornix-battery [--name Cornix] [--json] [--timeout 5]
//
// 原理：cornix_left 作为 central 开启了 CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_PROXY，
// 对主机同时暴露两个 Battery Service (0x180F)：
//   - Zephyr 自带的 BAS：central（左半）电量，Battery Level 特征值没有 CUD 描述符；
//   - ZMK 的代理 BAS：每个外设一个 Battery Level，带 CUD 描述符 "Peripheral N"。
// 按 CUD 区分左右，而不是依赖读取回调的先后顺序。
// macOS 系统设置只显示第一个电量，这就是需要本工具的原因。
//
// 参考 Mighty Mitts (https://github.com/codyd51/Mighty-Mitts, MIT) 的 CoreBluetooth 读取思路，
// 精简为命令行工具，并以 CUD 描述符替代其按回调顺序猜测左右的做法。

import CoreBluetooth
import Foundation

let batteryServiceUUID = CBUUID(string: "180F")
let batteryLevelUUID = CBUUID(string: "2A19")
let userDescriptionUUID = CBUUID(string: CBUUIDCharacteristicUserDescriptionString)

struct Options {
    var name = "Cornix"
    var json = false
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
        case "--timeout":
            guard let s = args.popFirst(), let t = Double(s), t > 0 else { fail("--timeout 需要正数秒") }
            opts.timeout = t
        default:
            print("Usage: cornix-battery [--name Cornix] [--json] [--timeout 5]")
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

    init(_ opts: Options) {
        self.opts = opts
        super.init()
        central = CBCentralManager(delegate: self, queue: .main)
        DispatchQueue.main.asyncAfter(deadline: .now() + opts.timeout) { [self] in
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
        peripheral.discoverServices([batteryServiceUUID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        fail("连接失败：\(error?.localizedDescription ?? "未知错误")")
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        let services = (peripheral.services ?? []).filter { $0.uuid == batteryServiceUUID }
        guard error == nil, !services.isEmpty else { fail("未发现电池服务：\(error?.localizedDescription ?? "无 0x180F")") }
        pendingServices = services.count
        services.forEach { peripheral.discoverCharacteristics([batteryLevelUUID], for: $0) }
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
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
        guard error == nil, let byte = c.value?.first else { fail("读取电量失败：\(error?.localizedDescription ?? "空值")") }
        levels[ObjectIdentifier(c)] = Int(byte)
        finishIfDone()
    }

    func finishIfDone() {
        let ids = characteristics.map(ObjectIdentifier.init)
        if pendingServices == 0 && ids.isEmpty { fail("电池服务中没有 Battery Level 特征值。") }
        guard pendingServices == 0, ids.allSatisfy({ levels[$0] != nil && labels[$0] != nil }) else { return }

        // 无 dongle 布局：central = 左半，Peripheral 0 = 右半；其它布局（如 dongle）保留原始标签。
        var result = Dictionary(ids.map { (labels[$0]!, levels[$0]!) }, uniquingKeysWith: { a, _ in a })
        if Set(result.keys) == ["central", "Peripheral 0"] {
            result = ["left": result["central"]!, "right": result["Peripheral 0"]!]
        }
        let keys = result.keys.sorted { order($0) < order($1) }

        if opts.json {
            let data = try! JSONSerialization.data(withJSONObject: result, options: [.sortedKeys])
            print(String(data: data, encoding: .utf8)!)
        } else {
            print(keys.map { "\($0) \(result[$0]!)%" }.joined(separator: "  "))
        }
        exit(0)
    }

    func order(_ key: String) -> String {
        ["left": "0", "central": "1", "right": "2"][key] ?? "3" + key
    }
}

let reader = BatteryReader(parseOptions())
dispatchMain()
