// cornix-battery — 在 macOS 上读取 Cornix 左右两半的电量、固件版本、无线链路遥测与崩溃日志。
//
// 构建：swiftc -O tools/cornix-battery.swift -o /opt/homebrew/bin/cornix-battery
// 用法：cornix-battery [--name Cornix] [--json] [--fw] [--crashes] [--diag] [--timeout 5]
//
// 原理：cornix_left 作为 central 开启了 CONFIG_ZMK_SPLIT_BLE_CENTRAL_BATTERY_LEVEL_PROXY，
// 对主机同时暴露两个 Battery Service (0x180F)：
//   - Zephyr 自带的 BAS：central（左半）电量，Battery Level 特征值没有 CUD 描述符；
//   - ZMK 的代理 BAS：每个外设一个 Battery Level，带 CUD 描述符 "Peripheral N"。
// 按 CUD 区分左右，而不是依赖读取回调的先后顺序。
// macOS 系统设置只显示第一个电量，这就是需要本工具的原因。
// --fw 额外读取 Device Information Service 的 Firmware Revision (0x2A26)。
// --crashes 读取左半的崩溃日志（boards/shields/cornix_indicator/cornix_crash_gatt.c）。
// --diag 读取双半全量诊断报告（双侧精确 mV / %、双侧固件一致性、分体与主机实时 RSSI /
//        动态发射功率 / 连接参数 / 断连与软自愈计数，以及左右双半崩溃日志；右半离线时保留最后缓存）。

import CoreBluetooth
import Foundation

let batteryServiceUUID = CBUUID(string: "180F")
let batteryLevelUUID = CBUUID(string: "2A19")
let userDescriptionUUID = CBUUID(string: CBUUIDCharacteristicUserDescriptionString)
let deviceInfoServiceUUID = CBUUID(string: "180A")
let firmwareRevisionUUID = CBUUID(string: "2A26")
// 与 cornix_diag.h / cornix_crash_gatt.c 保持一致。
let crashServiceUUID = CBUUID(string: "7F70C18A-56C4-4BAE-85E2-124B362AEA0D")
let crashLogUUID = CBUUID(string: "F914C67C-BBB0-4248-B3A2-83F4452C9F8F")
let diagReportUUID = CBUUID(string: "52C81B21-4F1E-47D5-9B64-2C9D18E7A301")

struct Options {
    var name = "Cornix"
    var json = false
    var fw = false
    var crashes = false
    var diag = false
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
        case "--diag": opts.diag = true
        case "--timeout":
            guard let s = args.popFirst(), let t = Double(s), t > 0 else { fail("--timeout 需要正数秒") }
            opts.timeout = t
        default:
            print("Usage: cornix-battery [--name Cornix] [--json] [--fw] [--crashes] [--diag] [--timeout 5]")
            exit(arg == "-h" || arg == "--help" ? 0 : 1)
        }
    }
    return opts
}

func decodeCrashRecords(bytes: [UInt8], offset: Int, count: Int, total: Int) -> [[String: Any]] {
    func word(_ record: Int, _ index: Int) -> UInt32 {
        let base = offset + record * 32 + index * 4
        return (0..<4).reduce(UInt32(0)) { $0 | UInt32(bytes[base + $1]) << (8 * $1) }
    }
    let kinds: [UInt32: String] = [1: "fatal", 2: "watchdog", 3: "lockup"]
    let reasons: [UInt32: String] = [0: "CPU_EXCEPTION", 1: "SPURIOUS_IRQ", 2: "STACK_CHK_FAIL",
                                     3: "KERNEL_OOPS", 4: "KERNEL_PANIC"]
    let hex = { (v: UInt32) in String(format: "0x%08x", v) }
    var records: [[String: Any]] = []
    for i in 0..<count {
        let kind = kinds[word(i, 0) & 0xFF] ?? "unknown"
        var r: [String: Any] = ["index": max(total - count, 0) + i + 1, "kind": kind,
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
    return records
}

func formatCrashLines(side: String, total: Int, records: [[String: Any]], indent: String = "") -> [String] {
    if total == 0 {
        return ["\(indent)\(side)无崩溃记录"]
    }
    var lines = ["\(indent)\(side)崩溃日志：共 \(total) 条\(records.count < total ? "，显示最近 \(records.count) 条" : "")"]
    for r in records {
        var line = "\(indent)#\(r["index"]!)  \(r["kind"]!)"
        if r["kind"] as? String == "fatal" {
            line += "  \(r["reason"]!)  pc=\(r["pc"]!) lr=\(r["lr"]!) thread=\(r["thread"]!)"
        } else {
            line += "  reset_cause=\(r["reset_cause"]!)"
        }
        line += "  fw=\(r["fw"]!)  连续第 \(r["crash_count"]!) 次"
        lines.append(line)
    }
    return lines
}

func formatDuration(_ seconds: UInt32) -> String {
    let h = seconds / 3600
    let m = (seconds % 3600) / 60
    let s = seconds % 60
    if h > 0 { return "\(h)h \(m)m" }
    if m > 0 { return "\(m)m \(s)s" }
    return "\(s)s"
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
    var leftCrashData: Data?
    var diagData: Data?

    init(_ opts: Options) {
        self.opts = opts
        super.init()
        central = CBCentralManager(delegate: self, queue: .main)
        DispatchQueue.main.asyncAfter(deadline: .now() + opts.timeout) { [self] in
            if opts.diag {
                fail("超时：\(opts.timeout)s 内未读到完整诊断数据。确认左半已刷入支持 --diag 的最新固件并已连接这台 Mac。")
            }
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

        let connected = central.retrieveConnectedPeripherals(withServices: [batteryServiceUUID])
        guard let p = connected.first(where: { ($0.name ?? "").localizedCaseInsensitiveContains(opts.name) }) else {
            let names = connected.compactMap(\.name).joined(separator: ", ")
            fail("未找到已连接的 \"\(opts.name)\"。当前带电池服务的设备：\(names.isEmpty ? "无" : names)")
        }
        peripheral = p
        p.delegate = self
        central.connect(p)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        if opts.diag {
            peripheral.discoverServices([crashServiceUUID, batteryServiceUUID])
            return
        }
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
        if opts.diag {
            guard error == nil, let diagSvc = peripheral.services?.first(where: { $0.uuid == crashServiceUUID }) else {
                fail("未发现诊断服务：左半固件太旧，或不是 cornix_left（central）固件。")
            }
            peripheral.discoverCharacteristics([diagReportUUID, crashLogUUID], for: diagSvc)
            let basServices = (peripheral.services ?? []).filter { $0.uuid == batteryServiceUUID }
            pendingServices = basServices.count
            basServices.forEach { peripheral.discoverCharacteristics([batteryLevelUUID], for: $0) }
            return
        }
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
            if opts.diag {
                guard let diagChar = service.characteristics?.first(where: { $0.uuid == diagReportUUID }) else {
                    fail("固件尚未支持 --diag 特征值，请重新刷入最新左半固件。")
                }
                peripheral.readValue(for: diagChar)
                if let crashChar = service.characteristics?.first(where: { $0.uuid == crashLogUUID }) {
                    peripheral.readValue(for: crashChar)
                } else {
                    leftCrashData = Data([1, 32, 0, 0])
                }
                return
            }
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
        if c.uuid == diagReportUUID {
            guard error == nil, let data = c.value else { fail("读取诊断特征值失败：\(error?.localizedDescription ?? "空值")") }
            diagData = data
            finishIfDone()
            return
        }
        if c.uuid == crashLogUUID {
            guard error == nil, let data = c.value else { fail("读取崩溃日志失败：\(error?.localizedDescription ?? "空值")") }
            if opts.diag {
                leftCrashData = data
                finishIfDone()
                return
            }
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
        if !opts.diag && pendingServices == 0 && ids.isEmpty { fail("电池服务中没有 Battery Level 特征值。") }
        guard pendingServices == 0, ids.allSatisfy({ levels[$0] != nil && labels[$0] != nil }) else { return }

        if opts.diag {
            guard let diagData, let leftCrashData else { return }
            let basMap = Dictionary(ids.map { (labels[$0]!, levels[$0]!) }, uniquingKeysWith: { a, _ in a })
            printDiagReport(diagData, leftCrashData: leftCrashData, proxyRightPct: basMap["Peripheral 0"])
        }

        guard !opts.fw || firmware != nil else { return }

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

    func printCrashLog(_ data: Data) -> Never {
        let bytes = [UInt8](data)
        guard bytes.count >= 4, bytes[0] == 1, bytes[1] == 32 else {
            fail("崩溃日志格式不认识（version=\(bytes.first ?? 0)），请更新 cornix-battery。")
        }
        let total = Int(bytes[2]) | Int(bytes[3]) << 8
        let count = (bytes.count - 4) / 32
        let records = decodeCrashRecords(bytes: bytes, offset: 4, count: count, total: total)

        if opts.json {
            let object: [String: Any] = ["total": total, "records": records]
            let out = try! JSONSerialization.data(withJSONObject: object, options: [.sortedKeys])
            print(String(data: out, encoding: .utf8)!)
        } else {
            formatCrashLines(side: "左半", total: total, records: records).forEach { print($0) }
        }
        exit(0)
    }

    /// 解码 cornix_host_diag_report（136 字节固定头 + 最多 6 条右半 32 字节崩溃记录，定义见 cornix_diag.h）。
    func printDiagReport(_ data: Data, leftCrashData: Data, proxyRightPct: Int?) -> Never {
        let b = [UInt8](data)
        guard b.count >= 136, b[0] == 1 else {
            fail("诊断数据格式不兼容（len=\(b.count), version=\(b.first ?? 0)），请更新 cornix-battery。")
        }
        func u16(_ off: Int) -> UInt16 { UInt16(b[off]) | (UInt16(b[off + 1]) << 8) }
        func u32(_ off: Int) -> UInt32 {
            (0..<4).reduce(UInt32(0)) { $0 | (UInt32(b[off + $1]) << (8 * $1)) }
        }
        func i8(_ off: Int) -> Int { Int(Int8(bitPattern: b[off])) }
        func cstr(_ off: Int, _ maxLen: Int) -> String {
            let slice = b[off..<(off + maxLen)].prefix { $0 != 0 }
            return String(bytes: slice, encoding: .utf8) ?? ""
        }

        let flags = b[1]
        let usbHidReady = (flags & (1 << 0)) != 0
        let leftVbus = (flags & (1 << 1)) != 0
        let leftBattValid = (flags & (1 << 2)) != 0
        let idleMode = (flags & (1 << 3)) != 0
        let peerConnected = (flags & (1 << 4)) != 0
        let peerEverSeen = (flags & (1 << 5)) != 0
        let rightVbus = (flags & (1 << 6)) != 0
        let rightBattValid = (flags & (1 << 7)) != 0

        let leftPct = Int(b[2])
        let rightPct = peerEverSeen ? Int(b[3]) : (proxyRightPct ?? 0)
        let leftMv = Int(u16(4))
        let rightMv = Int(u16(6))
        let leftUptimeS = u32(8)
        let rightUptimeS = u32(12)
        let rightAgeS = u32(16)
        let leftFwHash = String(format: "%08x", u32(20))
        let rightFwHash = String(format: "%08x", u32(24))
        let leftFwRev = cstr(28, 40)
        let rightFwRev = cstr(68, 40)

        let splitTxDbm = i8(108)
        let splitRssiDbm = i8(109)
        let hostProfile = Int(b[110])
        let hostRssiDbm = i8(111)
        let splitIntervalUnits = Int(u16(112))
        let splitLatency = Int(u16(114))
        let splitTimeout10ms = Int(u16(116))
        let splitDisconnects = Int(u16(118))
        let splitSoftKicks = Int(u16(120))
        let hostSoftKicks = Int(u16(122))
        let hostIntervalUnits = Int(u16(124))
        let hostLatency = Int(u16(126))
        let leftCrashTotal = Int(u16(128))
        let rightCrashTotal = Int(u16(130))
        let rightCrashCount = min(Int(b[132]), (b.count - 136) / 32)
        let peerSvcMissing = b[133] != 0

        let lcBytes = [UInt8](leftCrashData)
        let leftRecords: [[String: Any]]
        if lcBytes.count >= 4, lcBytes[0] == 1, lcBytes[1] == 32 {
            let lTotal = Int(lcBytes[2]) | (Int(lcBytes[3]) << 8)
            leftRecords = decodeCrashRecords(bytes: lcBytes, offset: 4, count: (lcBytes.count - 4) / 32, total: lTotal)
        } else {
            leftRecords = []
        }
        let rightRecords = decodeCrashRecords(bytes: b, offset: 136, count: rightCrashCount, total: rightCrashTotal)
        let fwMatch = peerEverSeen && !rightFwRev.isEmpty && leftFwRev == rightFwRev && leftFwHash == rightFwHash

        if opts.json {
            let leftCrashes: [String: Any] = ["total": leftCrashTotal, "records": leftRecords]
            let leftObj: [String: Any] = [
                "battery_pct": leftPct,
                "battery_mv": leftBattValid ? (leftMv as Any) : NSNull(),
                "charging": leftVbus,
                "uptime_s": Int(leftUptimeS),
                "fw_rev": leftFwRev,
                "fw_hash": leftFwHash,
                "crashes": leftCrashes,
            ]
            let rightCrashes: [String: Any] = ["total": rightCrashTotal, "records": rightRecords]
            let rightObj: [String: Any] = [
                "connected": peerConnected,
                "telemetry_synced": peerEverSeen,
                "diag_service_missing": peerSvcMissing,
                "sync_age_s": peerEverSeen ? (Int(rightAgeS) as Any) : NSNull(),
                "battery_pct": (peerEverSeen || peerConnected) ? (rightPct as Any) : NSNull(),
                "battery_mv": (peerEverSeen && rightBattValid) ? (rightMv as Any) : NSNull(),
                "charging": peerEverSeen ? (rightVbus as Any) : NSNull(),
                "uptime_s": peerEverSeen ? (Int(rightUptimeS) as Any) : NSNull(),
                "fw_rev": peerEverSeen ? (rightFwRev as Any) : NSNull(),
                "fw_hash": peerEverSeen ? (rightFwHash as Any) : NSNull(),
                "crashes": rightCrashes,
            ]
            let splitObj: [String: Any] = [
                "connected": peerConnected,
                "mode": idleMode ? "idle" : "active",
                "interval_ms": Double(splitIntervalUnits) * 1.25,
                "latency": splitLatency,
                "timeout_ms": splitTimeout10ms * 10,
                "rssi_dbm": splitRssiDbm == -127 ? NSNull() : (splitRssiDbm as Any),
                "tx_power_dbm": splitTxDbm,
                "disconnects": splitDisconnects,
                "soft_kicks": splitSoftKicks,
            ]
            let hostObj: [String: Any] = [
                "profile": hostProfile,
                "usb_hid_ready": usbHidReady,
                "interval_ms": Double(hostIntervalUnits) * 1.25,
                "latency": hostLatency,
                "rssi_dbm": hostRssiDbm == -127 ? NSNull() : (hostRssiDbm as Any),
                "tx_power_dbm": 8,
                "soft_kicks": hostSoftKicks,
            ]
            let linksObj: [String: Any] = ["split": splitObj, "host": hostObj]
            let obj: [String: Any] = [
                "left": leftObj,
                "right": rightObj,
                "firmware_match": peerEverSeen ? (fwMatch as Any) : NSNull(),
                "links": linksObj,
            ]
            let out = try! JSONSerialization.data(withJSONObject: obj, options: [.sortedKeys])
            print(String(data: out, encoding: .utf8)!)
            exit(0)
        }

        let leftMvStr = leftBattValid ? "\(leftMv) mV" : "采样中"
        let leftChgStr = leftVbus ? "充电中" : "未充电"
        print("电池与电源")
        print("  左半: \(leftPct)% (\(leftMvStr))  \(leftChgStr)  运行 \(formatDuration(leftUptimeS))")
        if peerEverSeen {
            let rMvStr = rightBattValid ? "\(rightMv) mV" : "未知 mV"
            let rChgStr = rightVbus ? "充电中" : "未充电"
            let stateTag = peerConnected
                ? "在线，同步于 \(formatDuration(rightAgeS)) 前"
                : "离线，最后同步于 \(formatDuration(rightAgeS)) 前"
            print("  右半: \(rightPct)% (\(rMvStr))  \(rChgStr)  运行 \(formatDuration(rightUptimeS))  [\(stateTag)]")
        } else if peerConnected {
            let hint = peerSvcMissing ? "右半固件较旧（无遥测服务）" : "首次遥测同步中（请稍候再试）"
            print("  右半: \(rightPct)%  [在线，\(hint)]")
        } else {
            print("  右半: 离线（本次开机尚未连接过右半）")
        }

        print("固件版本")
        print("  左半: \(leftFwRev) (\(leftFwHash))")
        if peerEverSeen {
            let badge = fwMatch ? "✓ 双侧一致" : "⚠ 左右固件不一致！"
            print("  右半: \(rightFwRev) (\(rightFwHash))  \(badge)")
        } else {
            print("  右半: 未知\(peerSvcMissing ? "（请给右半刷入最新固件）" : "")")
        }

        print("无线链路")
        if peerConnected {
            let modeStr = idleMode ? "空闲降频态" : "活跃打字态"
            let intMs = String(format: "%.2f", Double(splitIntervalUnits) * 1.25)
            let rssiStr = splitRssiDbm == -127 ? "待采样" : "\(splitRssiDbm) dBm"
            let txStr = splitTxDbm >= 0 ? "+\(splitTxDbm) dBm" : "\(splitTxDbm) dBm"
            print("  分体: 已连接 (\(modeStr))  间隔 \(intMs) ms / lat \(splitLatency) (超时 \(splitTimeout10ms * 10) ms)  RSSI \(rssiStr)  TX \(txStr)  断连 \(splitDisconnects) / 软自愈 \(splitSoftKicks)")
        } else {
            print("  分体: 未连接 (\(idleMode ? "空闲" : "活跃"))  累计断连 \(splitDisconnects) / 软自愈 \(splitSoftKicks)")
        }
        let hIntMs = String(format: "%.2f", Double(hostIntervalUnits) * 1.25)
        let hRssiStr = hostRssiDbm == -127 ? "待采样" : "\(hostRssiDbm) dBm"
        let outTag = usbHidReady ? "USB 优先 + BLE" : "BLE"
        print("  主机: Profile \(hostProfile) (\(outTag))  间隔 \(hIntMs) ms / lat \(hostLatency)  RSSI \(hRssiStr)  TX +8 dBm  软自愈 \(hostSoftKicks)")

        print("崩溃记录")
        formatCrashLines(side: "左半", total: leftCrashTotal, records: leftRecords, indent: "  ").forEach { print($0) }
        if peerEverSeen {
            formatCrashLines(side: "右半", total: rightCrashTotal, records: rightRecords, indent: "  ").forEach { print($0) }
        } else {
            print("  右半暂无崩溃遥测")
        }
        exit(0)
    }

    func order(_ key: String) -> String {
        ["left": "0", "central": "1", "right": "2"][key] ?? "3" + key
    }
}

let reader = BatteryReader(parseOptions())
dispatchMain()
