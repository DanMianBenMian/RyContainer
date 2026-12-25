import Foundation

/// Starts the real ARM64 kernel engine and reports only low-level raw logs.
///
/// There is no synthetic Chinese progress narrative here: everything printed to
/// the console comes from C/engine status strings or the guest UART sink, in
/// the same format as rycontainer.log.
@MainActor
final class RyContainerEngine: ObservableObject {
    @Published private(set) var running = false
    @Published private(set) var lastStatus = "待机"
    @Published private(set) var lastRC = 0
    @Published private(set) var showScreen = false

    private static let uartLock = NSLock()
    private static var uartLine = ""
    private static let uartSink: @convention(c) (CChar) -> Void = { ch in
        RyContainerEngine.feedUART(ch)
    }
    static let shared = RyContainerEngine()

    func start() {
        guard !running else { return }
        running = true
        lastStatus = "初始化"
        Task.detached(priority: .userInitiated) {
            await self.boot()
        }
    }

    func stop() {
        ry_engine_shutdown()
        running = false
        showScreen = false
        lastStatus = "已停止"
    }

    private func boot() async {
        let ram: UInt64 = 1536 * 1024 * 1024
        var status = RyEngineStatus()
        let initRC = ry_engine_init(ram, Int32(RY_BACKEND_INTERP), &status)
        RyLog.log("engine", "init rc=\(initRC) stage=\(status.stage) backend=\(status.backend) \(String(cString: ry_engine_detail(&status)))")
        guard initRC == 0 else {
            await finish(rc: Int(initRC), label: "init")
            return
        }

        ry_engine_set_uart(RyContainerEngine.uartSink)
        let selftestRC = ry_engine_selftest(&status)
        RyLog.log("engine", "selftest rc=\(selftestRC) \(String(cString: ry_engine_detail(&status)))")

        let kcURL = RyLog.documentsURL.appendingPathComponent("bootkc")
        guard let kc = try? Data(contentsOf: kcURL, options: .mappedIfSafe) else {
            RyLog.log("engine", "missing Documents/bootkc", level: .error)
            await finish(rc: -1, label: "missing bootkc")
            return
        }
        RyLog.log("engine", "kernelcache \(kc.count) bytes")

        let maxInsns: UInt64 = 8_000_000
        let rc = kc.withUnsafeBytes { raw -> Int32 in
            guard let base = raw.baseAddress else { return -1 }
            return ry_engine_boot_kernel(base, UInt64(kc.count), maxInsns, &status)
        }
        let detail = String(cString: ry_engine_detail(&status))
        RyLog.log("engine", "kernel rc=\(rc) \(detail)")
        await finish(rc: Int(rc), label: detail)
    }

    private func finish(rc: Int, label: String) async {
        lastRC = rc
        lastStatus = label
        showScreen = true
        running = false
    }

    private static func feedUART(_ ch: CChar) {
        uartLock.lock()
        if ch == 0x0a {
            let line = uartLine
            uartLine = ""
            uartLock.unlock()
            if !line.isEmpty { RyLog.log("tty", line, level: .guest) }
        } else if ch != 0x0d {
            uartLine.append(Character(UnicodeScalar(UInt8(bitPattern: ch))))
            if uartLine.count > 512 {
                let line = uartLine
                uartLine = ""
                uartLock.unlock()
                RyLog.log("tty", line, level: .guest)
            } else {
                uartLock.unlock()
            }
        } else {
            uartLock.unlock()
        }
    }
}
