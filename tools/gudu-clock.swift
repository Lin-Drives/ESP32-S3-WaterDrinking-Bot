// Send a local calendar proposal to an open GuDu clock window using CoreBluetooth.
import CoreBluetooth
import Foundation
import Darwin

let serviceID = CBUUID(string: "3D0F64BD-7799-4B5C-A56F-D6BD384D29DD")
let calendarID = CBUUID(string: "3D0F64BD-7799-4B5C-A56F-D6BD384D29DE")

func localPacket(_ date: Date, in zone: TimeZone) -> (data: Data, text: String)? {
    var calendar = Calendar(identifier: .gregorian)
    calendar.timeZone = zone
    let parts = calendar.dateComponents([.year, .month, .day, .hour, .minute, .second], from: date)
    guard let year = parts.year, (2000...2099).contains(year),
          let month = parts.month, let day = parts.day, let hour = parts.hour,
          let minute = parts.minute, let second = parts.second else { return nil }
    let data = Data([1, UInt8(year & 0xFF), UInt8(year >> 8), UInt8(month), UInt8(day),
                     UInt8(hour), UInt8(minute), UInt8(second)])
    let text = String(format: "%04d-%02d-%02d %02d:%02d:%02d", year, month, day, hour, minute, second)
    return (data, text)
}

final class GuDuClock: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {
    private let scanOnly: Bool
    private let deviceID: UUID?
    private var central: CBCentralManager!
    private var found = [UUID: CBPeripheral]()
    private var device: CBPeripheral?
    private var scanTimer: Timer?
    private var didScan = false
    private var sent: String?
    private(set) var result: Int32?

    init(scanOnly: Bool, deviceID: UUID?) {
        self.scanOnly = scanOnly
        self.deviceID = deviceID
        super.init()
        central = CBCentralManager(delegate: self, queue: nil,
                                   options: [CBCentralManagerOptionShowPowerAlertKey: false])
    }

    func finish(_ message: String, code: Int32) {
        guard result == nil else { return }
        result = code
        scanTimer?.invalidate()
        if central.isScanning { central.stopScan() }
        if let device, device.state != .disconnected {
            central.cancelPeripheralConnection(device)
        }
        if code == 0 { print(message) }
        else { FileHandle.standardError.write(Data((message + "\n").utf8)) }
    }

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        switch central.state {
        case .poweredOn:
            guard !didScan, result == nil else { return }
            didScan = true
            print("正在搜索已开启校时的咕嘟…")
            central.scanForPeripherals(withServices: [serviceID], options: nil)
            scanTimer = Timer.scheduledTimer(withTimeInterval: 5, repeats: false) { [weak self] _ in
                self?.completeScan()
            }
        case .unauthorized:
            finish("请在 macOS 系统设置的「隐私与安全性 → 蓝牙」允许当前终端访问蓝牙。", code: 1)
        case .poweredOff:
            finish("请开启 Mac 蓝牙，再运行工具。", code: 1)
        case .unsupported:
            finish("当前 Mac 环境无法使用 BLE。", code: 1)
        default:
            break
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        found[peripheral.identifier] = peripheral
    }

    private func completeScan() {
        guard result == nil else { return }
        central.stopScan()
        let devices = found.keys.sorted { $0.uuidString < $1.uuidString }
        if scanOnly {
            let list = devices.map { "GuDu  " + $0.uuidString }.joined(separator: "\n")
            finish(list.isEmpty ? "未发现开放的校时窗口。" : list, code: 0)
            return
        }
        let target: CBPeripheral?
        if let deviceID { target = found[deviceID] }
        else if devices.count == 1 { target = found[devices[0]] }
        else if devices.count > 1 {
            let list = devices.map(\.uuidString).joined(separator: "\n")
            finish("发现多个校时窗口，请用 --device 指定咕嘟。\n" + list, code: 1)
            return
        } else { target = nil }
        guard let target else {
            finish("未找到目标咕嘟。请在设备设置中开启蓝牙校时，再重试。", code: 1)
            return
        }
        device = target
        target.delegate = self
        central.connect(target, options: nil)
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        peripheral.discoverServices([serviceID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        finish("连接失败。\(error?.localizedDescription ?? "")", code: 1)
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
        if result == nil { finish("收到设备应答前蓝牙已断开，请检查设备上的校时窗口。", code: 1) }
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard error == nil, let service = peripheral.services?.first(where: { $0.uuid == serviceID }) else {
            finish("找不到校时服务。\(error?.localizedDescription ?? "")", code: 1)
            return
        }
        peripheral.discoverCharacteristics([calendarID], for: service)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        guard error == nil,
              let characteristic = service.characteristics?.first(where: { $0.uuid == calendarID }),
              characteristic.properties.contains(.write) else {
            finish("找不到可写入的校时特征。\(error?.localizedDescription ?? "")", code: 1)
            return
        }
        let zone = TimeZone.current
        guard let proposal = localPacket(Date(), in: zone) else {
            finish("Mac 日期超出设备的 2000–2099 年范围。", code: 1)
            return
        }
        sent = "\(proposal.text)（\(zone.identifier)）"
        peripheral.writeValue(proposal.data, for: characteristic, type: .withResponse)
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic, error: Error?) {
        guard error == nil, let sent else {
            finish("设备拒绝候选时间。请检查窗口是否到期，或是否已有时间待确认。\(error?.localizedDescription ?? "")",
                   code: 1)
            return
        }
        finish("已发送 \(sent)。请在咕嘟屏幕核对并点击「确认校时」。", code: 0)
    }
}

let args = Array(CommandLine.arguments.dropFirst())
let usage = "用法\n  tools/gudu-clock-macos.sh [--scan | --device UUID | --self-test]"
if args == ["--help"] || args == ["-h"] {
    print(usage)
    exit(0)
}
if args == ["--self-test"] {
    // 2024-03-01 01:30:00 UTC is still February 29 at UTC-8.
    let date = Date(timeIntervalSince1970: 1_709_256_600)
    let zone = TimeZone(secondsFromGMT: -8 * 3600)!
    guard let packet = localPacket(date, in: zone),
          packet.data == Data([1, 0xE8, 0x07, 2, 29, 17, 30, 0]),
          packet.text == "2024-02-29 17:30:00",
          localPacket(Date(timeIntervalSince1970: 0), in: zone) == nil else {
        FileHandle.standardError.write(Data("Mac 校时数据包测试失败。\n".utf8))
        exit(1)
    }
    print("Mac 校时数据包测试通过。")
    exit(0)
}
var deviceID: UUID?
if args.count == 2 && args[0] == "--device" { deviceID = UUID(uuidString: args[1]) }
guard args.isEmpty || args == ["--scan"] || deviceID != nil else {
    print(usage)
    exit(2)
}
let clock = GuDuClock(scanOnly: args == ["--scan"], deviceID: deviceID)
let deadline = ProcessInfo.processInfo.systemUptime + 20
while clock.result == nil && ProcessInfo.processInfo.systemUptime < deadline {
    RunLoop.main.run(until: Date(timeIntervalSinceNow: 0.1))
}
if clock.result == nil { clock.finish("蓝牙操作超时，请检查系统权限与设备校时窗口。", code: 1) }
exit(clock.result ?? 1)
