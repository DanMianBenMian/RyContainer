import Foundation
import Darwin

/// Starts the real ARM64 kernel engine and minimal EL0 IPA host.
///
/// Everything printed to the console comes from C/engine status strings or the
/// guest UART sink, plus live executed-instruction telemetry from ry_engine_live.
@MainActor
final class RyContainerEngine: ObservableObject {
    @Published private(set) var running = false
    @Published private(set) var lastStatus = "待机"
    @Published private(set) var lastRC = 0
    @Published private(set) var showScreen = false

    @Published private(set) var executedInsns: UInt64 = 0
    @Published private(set) var maxInsns: UInt64 = 0
    @Published private(set) var currentPC: UInt64 = 0
    @Published private(set) var liveStage: UInt64 = 0
    @Published private(set) var mips: Double = 0
    @Published private(set) var stageText = "待机"
    @Published private(set) var lastAppDiag = ""
    @Published private(set) var activeApp: InstalledApp?

    private static let uartLock = NSLock()
    private static var uartLine = ""
    private static let uartSink: @convention(c) (CChar) -> Void = { ch in
        RyContainerEngine.feedUART(ch)
    }
    private static let hostWrite: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UInt64) -> Int64 = { _, text, len in
        guard let text, len > 0 else { return 0 }
        let n = min(len, 4096)
        var bytes = [UInt8]()
        bytes.reserveCapacity(Int(n))
        for i in 0..<Int(n) { bytes.append(UInt8(bitPattern: text[i])) }
        for b in bytes { RyContainerEngine.feedUART(CChar(bitPattern: b)) }
        return Int64(n)
    }
    private static let hostVfsRead: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UInt64, UnsafeMutableRawPointer?, UInt64) -> Int64 = { _, path, pathLen, buf, cap in
        guard let url = safeGuestPath(path, pathLen), let buf, cap > 0 else { return -1 }
        guard let data = try? Data(contentsOf: url) else { return -1 }
        let n = min(UInt64(data.count), cap)
        data.withUnsafeBytes { raw in
            if let base = raw.baseAddress { memcpy(buf, base, Int(n)) }
        }
        return Int64(n)
    }
    private static let hostVfsWrite: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UInt64, UnsafeMutableRawPointer?, UInt64) -> Int64 = { _, path, pathLen, buf, len in
        guard let url = safeGuestPath(path, pathLen), let buf, len > 0, len < (1 << 20) else { return -1 }
        let data = Data(bytes: buf, count: Int(len))
        do {
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                    withIntermediateDirectories: true)
            try data.write(to: url, options: .atomic)
            return Int64(len)
        } catch { return -1 }
    }

    private static func safeGuestPath(_ ptr: UnsafePointer<CChar>?, _ len: UInt64) -> URL? {
        guard let ptr, len > 0, len < 256 else { return nil }
        let bytes = Array(UnsafeBufferPointer(start: ptr, count: Int(len)))
        guard let s = String(bytes: bytes, encoding: .utf8),
              !s.contains(".."), !s.hasPrefix("/"), !s.contains("\0") else { return nil }
        let root = GuestData.shared.root
        let url = root.appendingPathComponent(s)
        guard url.path.hasPrefix(root.path + "/") else { return nil }
        return url
    }

    static let shared = RyContainerEngine()
    private var timer: Timer?
    private var lastSampleInsns: UInt64 = 0
    private var lastSampleTime = Date()

    init() {
        super.init()
        timer = Timer.scheduledTimer(withTimeInterval: 0.1, repeats: true) { [weak self] _ in
            Task { @MainActor in self?.pollLive() }
        }
    }

    private func pollLive() {
        var live = RyEngineLive()
        ry_engine_live(&live)
        let now = Date()
        let dt = now.timeIntervalSince(lastSampleTime)
        let delta = live.insns >= lastSampleInsns ? live.insns - lastSampleInsns : 0
        if dt > 0.01 {
            mips = Double(delta) / dt / 1_000_000.0
        }
        lastSampleInsns = live.insns
        lastSampleTime = now
        executedInsns = live.insns
        maxInsns = live.max_insns
        currentPC = live.pc
        liveStage = live.stage
    }

    private func ensureKernel() -> Bool {
        if KernelAssetManager.shared.check() { return true }
        stageText = "内核未就绪"
        _ = KernelAssetManager.shared.requestIfNeeded()
        return false
    }

    private func initEngine() -> Int32 {
        let ram: UInt64 = 1536 * 1024 * 1024
        var status = RyEngineStatus()
        let rc = ry_engine_init(ram, Int32(RY_BACKEND_INTERP), &status)
        RyLog.log("engine", "init rc=\(rc) stage=\(status.stage) backend=\(status.backend) \(String(cString: ry_engine_detail(&status)))")
        guard rc == 0 else {
            lastRC = Int(rc)
            lastStatus = String(cString: ry_engine_detail(&status))
            return rc
        }
        ry_engine_set_uart(RyContainerEngine.uartSink)
        var io = RyAppHostIO()
        io.write = RyContainerEngine.hostWrite
        io.vfs_read = RyContainerEngine.hostVfsRead
        io.vfs_write = RyContainerEngine.hostVfsWrite
        withUnsafePointer(to: &io) { ry_engine_set_host_io($0) }
        let selftestRC = ry_engine_selftest(&status)
        RyLog.log("engine", "selftest rc=\(selftestRC) \(String(cString: ry_engine_detail(&status)))")
        return 0
    }

    func start() {
        guard !running else { return }
        guard ensureKernel() else { return }
        running = true
        activeApp = nil
        stageText = "启动内核…"
        Task.detached(priority: .userInitiated) { await self.boot() }
    }

    func startApp(_ app: InstalledApp) {
        guard !running else { return }
        guard ensureKernel() else { return }
        running = true
        activeApp = app
        lastAppDiag = ""
        stageText = "加载 \(app.name)…"
        RyLog.log("host", "launch app \(app.id) -> \(GuestData.shared.appDir(for: app.id).appendingPathComponent("Source.ipa").lastPathComponent)")
        Task.detached(priority: .userInitiated) { await self.runApp(app) }
    }

    func stop() {
        ry_engine_shutdown()
        running = false
        showScreen = false
        stageText = "已停止"
        lastStatus = "已停止"
        activeApp = nil
        pollLive()
    }

    private func boot() async {
        guard initEngine() == 0 else {
            await finish(rc: Int(lastRC), label: lastStatus)
            return
        }
        let kcURL = KernelAssetManager.shared.kernelURLFile
        guard let kc = try? Data(contentsOf: kcURL, options: .mappedIfSafe) else {
            RyLog.log("engine", "missing Documents/bootkc", level: .error)
            await finish(rc: -1, label: "missing bootkc")
            return
        }
        RyLog.log("engine", "kernelcache \(kc.count) bytes")
        stageText = "执行内核…"

        var status = RyEngineStatus()
        let maxInsns: UInt64 = 8_000_000
        let rc = kc.withUnsafeBytes { raw -> Int32 in
            guard let base = raw.baseAddress else { return -1 }
            return ry_engine_boot_kernel(base, UInt64(kc.count), maxInsns, &status)
        }
        let detail = String(cString: ry_engine_detail(&status))
        RyLog.log("engine", "kernel rc=\(rc) \(detail)")
        await finish(rc: Int(rc), label: detail)
    }

    private func runApp(_ app: InstalledApp) async {
        guard initEngine() == 0 else {
            await finish(rc: Int(lastRC), label: lastStatus)
            return
        }
        let ipaURL = GuestData.shared.appDir(for: app.id).appendingPathComponent("Source.ipa")
        guard let ipa = try? Data(contentsOf: ipaURL, options: .mappedIfSafe) else {
            RyLog.log("app", "missing Source.ipa for \(app.id)", level: .error)
            await finish(rc: -1, label: "missing Source.ipa")
            return
        }
        RyLog.log("app", "ipa \(ipa.count) bytes, \(app.name) (\(app.id))")

        // Inspect first so users see the exact executable, dylib dependencies
        // and FairPlay state even when dyld/libSystem is not yet available.
        var info = RyAppInfo()
        var exec = [CChar](repeating: 0, count: 128)
        var inspectDiag = [CChar](repeating: 0, count: 256)
        let inspectRC = ipa.withUnsafeBytes { raw -> Int32 in
            guard let base = raw.baseAddress else { return -1 }
            return exec.withUnsafeMutableBufferPointer { ep in
                inspectDiag.withUnsafeMutableBufferPointer { dp in
                    ry_app_inspect_ipa(base, UInt64(ipa.count), &info, ep.baseAddress, ep.count,
                                       dp.baseAddress, dp.count)
                }
            }
        }
        let execName = exec.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
        let inspectText = inspectDiag.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
        if inspectRC == 0 {
            var line = "inspect exec=\(execName) arm64=\(info.cpu_type == 0x0100000c) cryptid=\(info.encrypted) dylibs=\(info.dylib_count) fixups=\(info.chained_format)"
            for i in 0..<Int(info.dylib_count) where i < 64 {
                let d = withUnsafeBytes(of: info.dylibs) { raw -> String in
                    guard let base = raw.baseAddress else { return "" }
                    let p = base.advanced(by: i * 192).assumingMemoryBound(to: CChar.self)
                    return String(cString: p)
                }
                line += " | \(d)"
            }
            RyLog.log("app", line)
        } else {
            RyLog.log("app", "inspect rc=\(inspectRC) \(inspectText)", level: .error)
        }

        stageText = "执行 \(app.name)…"
        var status = RyEngineStatus()
        var diag = [CChar](repeating: 0, count: 512)
        let maxInsns: UInt64 = 8_000_000
        let rc = ipa.withUnsafeBytes { raw -> Int32 in
            guard let base = raw.baseAddress else { return -1 }
            return diag.withUnsafeMutableBufferPointer { dp in
                ry_engine_run_ipa(base, UInt64(ipa.count), maxInsns, &status,
                                  dp.baseAddress, dp.count)
            }
        }
        let diagText = diag.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
        let detail = String(cString: ry_engine_detail(&status))
        RyLog.log("app", "run rc=\(rc) diag=\(diagText) status=\(detail)")
        await finish(rc: Int(rc), label: detail, diag: diagText)
    }

    private func finish(rc: Int, label: String, diag: String = "") async {
        lastRC = rc
        lastStatus = label
        lastAppDiag = diag
        stageText = rc == 0 ? "执行完成" : "执行中断 rc=\(rc)"
        showScreen = true
        running = false
        pollLive()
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
