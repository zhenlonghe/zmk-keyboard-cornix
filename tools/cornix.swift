// cornix — 在 macOS 上一次读出 Cornix 两半的电量、充电、固件、无线链路与崩溃记录。
//
// 构建：swiftc -O tools/cornix.swift -o /opt/homebrew/bin/cornix
// 用法：cornix [--json] [--name Cornix] [--timeout 8]
//
// 数据全部来自左半（cornix_left）诊断服务里的两个特征值：
//   - 诊断报告：cornix_crash_gatt.c 拼装的 cornix_host_diag_report（布局见 cornix_diag.h），
//     其中右半部分是左半经分体链路从右半（cornix_peer_diag_gatt.c）拉取后缓存的快照；
//   - 左半崩溃日志（布局见 cornix_recovery.h）。
// 左半在被读取时才会去刷新右半快照，所以第一次读到的右半数据可能是旧的：
// 右半在线但快照过期时，本工具会每隔 300 ms 重读，直到拿到新快照（最多 3 秒）。

import CoreBluetooth
import Foundation

// 与 cornix_diag.h 保持一致。
let diagServiceUUID = CBUUID(string: "7F70C18A-56C4-4BAE-85E2-124B362AEA0D")
let crashLogUUID = CBUUID(string: "F914C67C-BBB0-4248-B3A2-83F4452C9F8F")
let diagReportUUID = CBUUID(string: "52C81B21-4F1E-47D5-9B64-2C9D18E7A301")
// retrieveConnectedPeripherals 需要按服务过滤；键盘一定暴露 Battery Service。
let batteryServiceUUID = CBUUID(string: "180F")

let diagHeaderLen = 136
let crashRecordLen = 32
let freshAgeS: UInt32 = 2
let refreshInterval = 0.3
let refreshBudget = 3.0

struct Options {
    var name = "Cornix"
    var json = false
    var timeout = 8.0
}

func fail(_ message: String) -> Never {
    FileHandle.standardError.write((message + "\n").data(using: .utf8)!)
    exit(1)
}

func parseOptions() -> Options {
    var opts = Options()
    var args = CommandLine.arguments.dropFirst()
    let usage = "Usage: cornix [--json] [--name Cornix] [--timeout 8]"
    while let arg = args.popFirst() {
        switch arg {
        case "--json", "-j": opts.json = true
        case "--name", "-n":
            guard let n = args.popFirst() else { fail("--name needs a value") }
            opts.name = n
        case "--timeout", "-t":
            guard let s = args.popFirst(), let t = Double(s), t > 0 else { fail("--timeout needs a positive number of seconds") }
            opts.timeout = t
        case "-h", "--help":
            print(usage)
            exit(0)
        default:
            fail("Unknown option \(arg)\n\(usage)")
        }
    }
    return opts
}

// MARK: - 解码

struct CrashRecord {
    let index: Int
    let kind: String
    let reason: String?
    let pc, lr, thread, resetCause: UInt32
    let fw: String
    let streak: Int

    var json: [String: Any] {
        var r: [String: Any] = ["index": index, "kind": kind, "fw": fw, "crash_count": streak]
        if kind == "fatal" {
            r["reason"] = reason ?? ""
            r["pc"] = hex(pc)
            r["lr"] = hex(lr)
            r["thread"] = hex(thread)
        } else {
            r["reset_cause"] = hex(resetCause)
        }
        return r
    }

    var line: String {
        let detail = kind == "fatal"
            ? "\(reason ?? "?")  pc=\(hex(pc)) lr=\(hex(lr))"
            : "reset_cause=\(hex(resetCause))"
        return "#\(index) \(kind)  \(detail)  fw \(fw)  streak \(streak)"
    }
}

func hex(_ v: UInt32) -> String { String(format: "0x%08x", v) }

func decodeCrashes(_ b: [UInt8], offset: Int, count: Int, total: Int) -> [CrashRecord] {
    func word(_ i: Int, _ w: Int) -> UInt32 {
        let base = offset + i * crashRecordLen + w * 4
        return (0..<4).reduce(UInt32(0)) { $0 | UInt32(b[base + $1]) << (8 * $1) }
    }
    let kinds: [UInt32: String] = [1: "fatal", 2: "watchdog", 3: "lockup"]
    let reasons: [UInt32: String] = [0: "CPU_EXCEPTION", 1: "SPURIOUS_IRQ", 2: "STACK_CHK_FAIL",
                                     3: "KERNEL_OOPS", 4: "KERNEL_PANIC"]
    return (0..<count).map { i in
        CrashRecord(index: max(total - count, 0) + i + 1,
                    kind: kinds[word(i, 0) & 0xFF] ?? "unknown",
                    reason: reasons[word(i, 2)] ?? "\(word(i, 2))",
                    pc: word(i, 3), lr: word(i, 4), thread: word(i, 5), resetCause: word(i, 6),
                    fw: String(format: "%08x", word(i, 1)), streak: Int(word(i, 7)))
    }
}

struct Half {
    var pct = 0
    var mv: Int?
    var charging = false
    var uptimeS: UInt32 = 0
    var fwRev = ""
    var fwHash = ""
    var crashTotal = 0
    var crashes: [CrashRecord] = []
}

struct Report {
    var left = Half()
    var right = Half()
    var rightConnected = false
    var rightSeen = false       // 本次左半开机后至少同步过一次右半快照
    var rightAgeS: UInt32 = 0
    var rightSvcMissing = false // 右半在线但没有诊断特征值（右半固件过旧）
    var idle = false
    var splitIntervalMs = 0.0
    var splitLatency = 0
    var splitTimeoutMs = 0
    var splitRssi: Int?
    var splitTx = 8
    var splitDisconnects = 0
    var splitKicks = 0
    var usbHid = false
    var hostProfile = 0
    var hostIntervalMs = 0.0
    var hostLatency = 0
    var hostRssi: Int?
    var hostKicks = 0

    var rightStale: Bool { rightConnected && !rightSvcMissing && (!rightSeen || rightAgeS > freshAgeS) }
    var fwMatch: Bool { rightSeen && left.fwRev == right.fwRev && left.fwHash == right.fwHash }

    init(_ data: Data) {
        let b = [UInt8](data)
        guard b.count >= diagHeaderLen, b[0] == 1 else {
            fail("Unsupported diagnostic format (len=\(b.count), version=\(b.first ?? 0)). Update both the firmware and cornix.")
        }
        func u16(_ o: Int) -> Int { Int(b[o]) | Int(b[o + 1]) << 8 }
        func u32(_ o: Int) -> UInt32 { (0..<4).reduce(UInt32(0)) { $0 | UInt32(b[o + $1]) << (8 * $1) } }
        func i8(_ o: Int) -> Int { Int(Int8(bitPattern: b[o])) }
        func rssi(_ o: Int) -> Int? { i8(o) == -127 ? nil : i8(o) }
        func cstr(_ o: Int) -> String {
            String(bytes: b[o..<(o + 40)].prefix { $0 != 0 }, encoding: .utf8) ?? ""
        }
        let flag = { (bit: Int) in b[1] & UInt8(1 << bit) != 0 }

        usbHid = flag(0)
        left.charging = flag(1)
        idle = flag(3)
        rightConnected = flag(4)
        rightSeen = flag(5)
        right.charging = flag(6)

        left.pct = Int(b[2])
        left.mv = flag(2) ? u16(4) : nil
        left.uptimeS = u32(8)
        left.fwHash = String(format: "%08x", u32(20))
        left.fwRev = cstr(28)
        left.crashTotal = u16(128)

        right.pct = Int(b[3])
        right.mv = flag(7) ? u16(6) : nil
        rightAgeS = u32(16)
        right.uptimeS = u32(12)
        right.fwHash = String(format: "%08x", u32(24))
        right.fwRev = cstr(68)
        right.crashTotal = u16(130)
        let rCount = min(Int(b[132]), (b.count - diagHeaderLen) / crashRecordLen)
        right.crashes = decodeCrashes(b, offset: diagHeaderLen, count: rCount, total: right.crashTotal)
        rightSvcMissing = b[133] != 0

        splitTx = i8(108)
        splitRssi = rssi(109)
        hostProfile = Int(b[110])
        hostRssi = rssi(111)
        splitIntervalMs = Double(u16(112)) * 1.25
        splitLatency = u16(114)
        splitTimeoutMs = u16(116) * 10
        splitDisconnects = u16(118)
        splitKicks = u16(120)
        hostKicks = u16(122)
        hostIntervalMs = Double(u16(124)) * 1.25
        hostLatency = u16(126)
    }

    mutating func attachLeftCrashLog(_ data: Data) {
        let b = [UInt8](data)
        guard b.count >= 4, b[0] == 1, b[1] == UInt8(crashRecordLen) else { return }
        left.crashTotal = Int(b[2]) | Int(b[3]) << 8
        left.crashes = decodeCrashes(b, offset: 4, count: (b.count - 4) / crashRecordLen, total: left.crashTotal)
    }
}

// MARK: - 输出

func duration(_ s: UInt32) -> String {
    let (h, m) = (s / 3600, s % 3600 / 60)
    if h > 0 { return "\(h)h\(m)m" }
    if m > 0 { return "\(m)m\(s % 60)s" }
    return "\(s % 60)s"
}

func dbm(_ v: Int) -> String { v > 0 ? "+\(v) dBm" : "\(v) dBm" }

func ms(_ v: Double) -> String { String(format: v == v.rounded() ? "%.0f ms" : "%.2f ms", v) }

func pad(_ s: String, _ width: Int) -> String { s.padding(toLength: max(width, s.count), withPad: " ", startingAt: 0) }

// 各行共用同样的列宽，让两半与两条链路上下对齐。
func row(_ label: String, _ c1: String, _ c2: String, _ rest: String) -> String {
    "\(pad(label, 10))\(pad(c1, 8))\(pad(c2, 10))\(rest)"
}

func halfLine(_ label: String, _ h: Half) -> String {
    row(label, "\(h.pct)%", h.mv.map { "\($0) mV" } ?? "-- mV",
        "up \(duration(h.uptimeS))\(h.charging ? "  charging" : "")")
}

func linkLine(_ label: String, _ state: String, _ interval: Double, _ latency: Int, _ rssi: Int?, _ kicks: Int) -> String {
    row(label, state, ms(interval),
        "\(pad("lat \(latency)", 8))\(pad("RSSI \(rssi.map(dbm) ?? "--")", 15))recoveries \(kicks)")
}

func printText(_ r: Report) {
    if !r.rightSeen {
        print("Firmware  left \(r.left.fwRev), right unknown")
    } else if r.fwMatch {
        print("Firmware  \(r.left.fwRev)  (match)")
    } else {
        print("Firmware  MISMATCH  left \(r.left.fwRev) (\(r.left.fwHash))  right \(r.right.fwRev) (\(r.right.fwHash))")
    }

    print(halfLine("Left", r.left))
    if r.rightConnected && r.rightSvcMissing {
        print("Right     connected, firmware too old to report status")
    } else if r.rightConnected && r.rightSeen {
        var right = r.right
        right.uptimeS += r.rightAgeS
        print("\(halfLine("Right", right))\(r.rightStale ? "  (\(duration(r.rightAgeS)) ago)" : "")")
    } else if r.rightConnected {
        print("Right     connected, still syncing, try again shortly")
    } else if r.rightSeen {
        print("Right     offline  (\(duration(r.rightAgeS)) ago: \(r.right.pct)%\(r.right.mv.map { " \($0) mV" } ?? ""))")
    } else {
        print("Right     offline")
    }

    // Host = 左半 ↔ 电脑，Split = 左半 ↔ 右半。
    print(linkLine("Host", r.usbHid ? "USB" : "BLE \(r.hostProfile)", r.hostIntervalMs, r.hostLatency,
                   r.hostRssi, r.hostKicks))
    if r.rightConnected {
        print(linkLine("Split", r.idle ? "idle" : "active", r.splitIntervalMs, r.splitLatency, r.splitRssi, r.splitKicks)
            + "  drops \(r.splitDisconnects)  TX \(dbm(r.splitTx))")
    } else {
        print("Split     disconnected  recoveries \(r.splitKicks)  drops \(r.splitDisconnects)")
    }

    let rightTotal = r.rightSeen ? r.right.crashTotal : 0
    if r.left.crashTotal == 0 && rightTotal == 0 {
        print("Crashes   none")
    } else {
        print("Crashes   left \(r.left.crashTotal)  right \(r.rightSeen ? "\(rightTotal)" : "unknown")")
        r.left.crashes.forEach { print("  left  \($0.line)") }
        if r.rightSeen { r.right.crashes.forEach { print("  right \($0.line)") } }
    }
}

func printJSON(_ r: Report) {
    func half(_ h: Half) -> [String: Any] {
        ["battery_pct": h.pct, "battery_mv": h.mv as Any? ?? NSNull(), "charging": h.charging,
         "uptime_s": Int(h.uptimeS), "fw_rev": h.fwRev, "fw_hash": h.fwHash,
         "crashes": ["total": h.crashTotal, "records": h.crashes.map(\.json)]]
    }
    var right: [String: Any] = ["connected": r.rightConnected]
    if r.rightSeen {
        right.merge(half(r.right)) { a, _ in a }
        right["sync_age_s"] = Int(r.rightAgeS)
    }
    let obj: [String: Any] = [
        "left": half(r.left),
        "right": right,
        "firmware_match": r.rightSeen ? (r.fwMatch as Any) : NSNull(),
        "split": ["connected": r.rightConnected, "mode": r.idle ? "idle" : "active",
                  "interval_ms": r.splitIntervalMs, "latency": r.splitLatency, "timeout_ms": r.splitTimeoutMs,
                  "rssi_dbm": r.splitRssi as Any? ?? NSNull(), "tx_power_dbm": r.splitTx,
                  "disconnects": r.splitDisconnects, "soft_kicks": r.splitKicks],
        "host": ["usb": r.usbHid, "profile": r.hostProfile, "interval_ms": r.hostIntervalMs,
                 "latency": r.hostLatency, "rssi_dbm": r.hostRssi as Any? ?? NSNull(),
                 "soft_kicks": r.hostKicks],
    ]
    let data = try! JSONSerialization.data(withJSONObject: obj, options: [.sortedKeys])
    print(String(data: data, encoding: .utf8)!)
}

// MARK: - 蓝牙

final class Reader: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    let opts: Options
    var central: CBCentralManager!
    var peripheral: CBPeripheral?
    var diagChar: CBCharacteristic?
    var crashChar: CBCharacteristic?
    var report: Report?
    var refreshDeadline: Date?

    init(_ opts: Options) {
        self.opts = opts
        super.init()
        central = CBCentralManager(delegate: self, queue: .main)
        DispatchQueue.main.asyncAfter(deadline: .now() + opts.timeout) {
            fail("Timed out after \(opts.timeout)s. Check that the keyboard is connected to this Mac and the left half runs cornix_left firmware.")
        }
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn: break
        case .unauthorized: fail("No Bluetooth permission. Allow your terminal in System Settings > Privacy & Security > Bluetooth.")
        case .unknown, .resetting: return
        default: fail("Bluetooth unavailable (state=\(central.state.rawValue)).")
        }
        let connected = central.retrieveConnectedPeripherals(withServices: [batteryServiceUUID])
        guard let p = connected.first(where: { ($0.name ?? "").localizedCaseInsensitiveContains(opts.name) }) else {
            let names = connected.compactMap(\.name).joined(separator: ", ")
            fail("No connected device matches \"\(opts.name)\". Connected devices: \(names.isEmpty ? "none" : names)")
        }
        peripheral = p
        p.delegate = self
        central.connect(p)
    }

    func centralManager(_ central: CBCentralManager, didConnect p: CBPeripheral) {
        p.discoverServices([diagServiceUUID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect p: CBPeripheral, error: Error?) {
        fail("Connection failed: \(error?.localizedDescription ?? "unknown error")")
    }

    func peripheral(_ p: CBPeripheral, didDiscoverServices error: Error?) {
        guard let svc = p.services?.first(where: { $0.uuid == diagServiceUUID }) else {
            fail("No diagnostic service: the left half firmware is too old or not cornix_left.")
        }
        p.discoverCharacteristics([diagReportUUID, crashLogUUID], for: svc)
    }

    func peripheral(_ p: CBPeripheral, didDiscoverCharacteristicsFor svc: CBService, error: Error?) {
        diagChar = svc.characteristics?.first { $0.uuid == diagReportUUID }
        crashChar = svc.characteristics?.first { $0.uuid == crashLogUUID }
        guard let diagChar else { fail("The left half firmware is too old. Flash the latest version.") }
        p.readValue(for: diagChar)
    }

    func peripheral(_ p: CBPeripheral, didUpdateValueFor c: CBCharacteristic, error: Error?) {
        guard error == nil, let data = c.value else {
            fail("Read failed: \(error?.localizedDescription ?? "empty value")")
        }
        if c.uuid == diagReportUUID {
            let r = Report(data)
            report = r
            // 这次读取已让左半去刷新右半快照；过期就稍后重读。
            if r.rightStale {
                let deadline = refreshDeadline ?? Date().addingTimeInterval(refreshBudget)
                refreshDeadline = deadline
                if Date() < deadline {
                    DispatchQueue.main.asyncAfter(deadline: .now() + refreshInterval) { p.readValue(for: c) }
                    return
                }
            }
            if let crashChar { p.readValue(for: crashChar) } else { finish() }
        } else if c.uuid == crashLogUUID {
            report?.attachLeftCrashLog(data)
            finish()
        }
    }

    func finish() -> Never {
        guard let report else { fail("No diagnostic data.") }
        opts.json ? printJSON(report) : printText(report)
        exit(0)
    }
}

let reader = Reader(parseOptions())
dispatchMain()
