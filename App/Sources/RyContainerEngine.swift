import Foundation
import Darwin

/// Host callbacks and the C engine worker.
///
/// Deliberately NON-isolated: `ry_interp_run` with max_insns=0 runs forever
/// until the host requests a stop, so it MUST execute on a detached worker
/// thread. Calling a @MainActor method from `Task.detached` would hop back to
/// the main thread and freeze the entire UI (including document picker
/// delegate callbacks, which UIKit delivers on the main thread).
enum RyEngineHost {
    struct WorkerResult: Sendable {
        let rc: Int32
        let label: String
        let diag: String
    }

    static let uartLock = NSLock()
    static var uartLine = ""

    static let uartSink: @convention(c) (CChar) -> Void = { ch in
        feedUART(ch)
    }
    static let hostWrite: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UInt64) -> Int64 = { _, text, len in
        guard let text, len > 0 else { return 0 }
        let n = min(len, 4096)
        var bytes = [UInt8]()
        bytes.reserveCapacity(Int(n))
        for i in 0..<Int(n) { bytes.append(UInt8(bitPattern: text[i])) }
        for b in bytes { feedUART(CChar(bitPattern: b)) }
        return Int64(n)
    }
    static let hostVfsRead: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UInt64, UnsafeMutableRawPointer?, UInt64) -> Int64 = { _, path, pathLen, buf, cap in
        guard let url = safeGuestPath(path, pathLen), let buf, cap > 0 else { return -1 }
        guard let data = try? Data(contentsOf: url) else { return -1 }
        let n = min(UInt64(data.count), cap)
        data.withUnsafeBytes { raw in
            if let base = raw.baseAddress { memcpy(buf, base, Int(n)) }
        }
        return Int64(n)
    }
    static let hostVfsWrite: @convention(c) (UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UInt64, UnsafeRawPointer?, UInt64) -> Int64 = { _, path, pathLen, buf, len in
        guard let url = safeGuestPath(path, pathLen), let buf, len > 0, len < (1 << 20) else { return -1 }
        let data = Data(bytes: buf, count: Int(len))
        do {
            try FileManager.default.createDirectory(at: url.deletingLastPathComponent(),
                                                    withIntermediateDirectories: true)
            try data.write(to: url, options: .atomic)
            return Int64(len)
        } catch { return -1 }
    }

    static func safeGuestPath(_ ptr: UnsafePointer<CChar>?, _ len: UInt64) -> URL? {
        guard let ptr, len > 0, len < 256 else { return nil }
        let bytes = UnsafeBufferPointer(start: ptr, count: Int(len)).map { UInt8(bitPattern: $0) }
        guard let s = String(bytes: bytes, encoding: .utf8),
              !s.contains(".."), !s.hasPrefix("/"), !s.contains("\0") else { return nil }
        let root = GuestData.shared.root
        let url = root.appendingPathComponent(s)
        guard url.path.hasPrefix(root.path + "/") else { return nil }
        return url
    }

    static func feedUART(_ ch: CChar) {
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

    static func initEngine() -> (Int32, String) {
        let ram: UInt64 = 1536 * 1024 * 1024
        var status = RyEngineStatus()
        let rc = ry_engine_init(ram, Int32(RY_BACKEND_INTERP), &status)
        let detail = String(cString: ry_engine_detail(&status))
        RyLog.log("engine", "init rc=\(rc) stage=\(status.stage) backend=\(status.backend) \(detail)")
        guard rc == 0 else { return (rc, detail) }
        ry_engine_set_uart(uartSink)
        var io = RyAppHostIO()
        io.write = hostWrite
        io.vfs_read = hostVfsRead
        io.vfs_write = hostVfsWrite
        withUnsafePointer(to: &io) { ry_engine_set_host_io($0) }
        RyDscHost.attach()
        var st = RyEngineStatus()
        let selftestRC = ry_engine_selftest(&st)
        let selftestDetail = String(cString: ry_engine_detail(&st))
        RyLog.log("engine", "selftest rc=\(selftestRC) \(selftestDetail)")
        return (0, selftestDetail)
    }

    static func boot(kcURL: URL) -> WorkerResult {
        let (irc, idetail) = initEngine()
        guard irc == 0 else {
            return WorkerResult(rc: irc, label: idetail, diag: "")
        }
        guard let kc = try? Data(contentsOf: kcURL, options: .mappedIfSafe) else {
            RyLog.log("engine", "missing Documents/bootkc", level: .error)
            return WorkerResult(rc: -1, label: "missing bootkc", diag: "")
        }
        RyLog.log("engine", "kernelcache \(kc.count) bytes")
        var status = RyEngineStatus()
        let rc = kc.withUnsafeBytes { raw -> Int32 in
            guard let base = raw.baseAddress else { return -1 }
            return ry_engine_boot_kernel(base, UInt64(kc.count), 0, &status)
        }
        let detail = String(cString: ry_engine_detail(&status))
        RyLog.log("engine", "kernel rc=\(rc) \(detail)")
        return WorkerResult(rc: rc, label: detail, diag: "")
    }

    static func runApp(_ app: InstalledApp, ipaURL: URL) -> WorkerResult {
        let (irc, idetail) = initEngine()
        guard irc == 0 else {
            return WorkerResult(rc: irc, label: idetail, diag: "")
        }
        guard let ipa = try? Data(contentsOf: ipaURL, options: .mappedIfSafe) else {
            RyLog.log("app", "missing Source.ipa for \(app.id)", level: .error)
            return WorkerResult(rc: -1, label: "missing Source.ipa", diag: "")
        }
        RyLog.log("app", "ipa \(ipa.count) bytes, \(app.name) (\(app.id))")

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

        var status = RyEngineStatus()
        var diag = [CChar](repeating: 0, count: 512)
        let rc = ipa.withUnsafeBytes { raw -> Int32 in
            guard let base = raw.baseAddress else { return -1 }
            return diag.withUnsafeMutableBufferPointer { dp in
                ry_engine_run_ipa(base, UInt64(ipa.count), 0, &status,
                                  dp.baseAddress, dp.count)
            }
        }
        let diagText = diag.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
        let detail = String(cString: ry_engine_detail(&status))
        RyLog.log("app", "run rc=\(rc) diag=\(diagText) status=\(detail)")
        if rc != 0 {
            var tpc = [UInt64](repeating: 0, count: 16)
            var tins = [UInt32](repeating: 0, count: 16)
            let n = ry_engine_last_trace(&tpc, &tins, 16)
            if n > 0 {
                var line = "last insns (\(n)): "
                for i in 0..<Int(n) {
                    line += String(format: "0x%llx:0x%08x ", tpc[i], tins[i])
                }
                RyLog.log("app", line)
            }
        }
        return WorkerResult(rc: rc, label: detail, diag: diagText)
    }
}

/// Starts the real ARM64 kernel engine and minimal EL0 IPA host.
///
/// UI state lives on the main actor; all C execution happens on a detached
/// worker thread via `RyEngineHost` so the UI and UIKit delegate callbacks
/// remain responsive during unlimited kernel execution.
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

    /// Native desktop session state (host-drawn, not a guest SpringBoard).
    @Published private(set) var desktopActive = false
    @Published private(set) var activeTaskID: String?
    @Published private(set) var minimizedTaskID: String?

    static let shared = RyContainerEngine()
    private var timer: Timer?
    private var lastSampleInsns: UInt64 = 0
    private var lastSampleTime = Date()
    private var epoch: UInt64 = 0
    private var stopping = false
    private var pendingApp: InstalledApp?

    init() {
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
        // Enter the native desktop only after kernel boot has settled.
        if running && !desktopActive && live.stage == 1 {
            if ry_engine_boot_ready() != 0 {
                desktopActive = true
                RyLog.log("desktop", "kernel boot settled at insns=\(live.insns), entering desktop")
            } else if stageText != "内核启动中…" {
                stageText = "内核启动中…"
            }
        }
    }

    private func ensureKernel() -> Bool {
        if KernelAssetManager.shared.check() { return true }
        stageText = "内核未就绪"
        return false
    }

    func start() {
        guard !running && !stopping else { return }
        guard ensureKernel() else { return }
        epoch &+= 1
        let e = epoch
        running = true
        activeApp = nil
        desktopActive = false
        activeTaskID = nil
        minimizedTaskID = nil
        stageText = "启动内核…"
        let kcURL = KernelAssetManager.shared.kernelURLFile
        // Dedicated OS thread: an unbounded C loop must not occupy a Swift
        // concurrency cooperative thread, and must never run on the main actor.
        Thread.detachNewThread {
            let result = RyEngineHost.boot(kcURL: kcURL)
            Task { @MainActor in self.finish(result: result, epoch: e) }
        }
    }

    func startApp(_ app: InstalledApp) {
        guard !running && !stopping else { return }
        guard ensureKernel() else { return }
        epoch &+= 1
        let e = epoch
        running = true
        activeApp = app
        lastAppDiag = ""
        stageText = "加载 \(app.name)…"
        let ipaURL = GuestData.shared.appDir(for: app.id).appendingPathComponent("Source.ipa")
        RyLog.log("host", "launch app \(app.id) -> \(ipaURL.lastPathComponent)")
        Thread.detachNewThread {
            let result = RyEngineHost.runApp(app, ipaURL: ipaURL)
            Task { @MainActor in self.finish(result: result, epoch: e) }
        }
    }

    /// Launch an app from the native desktop. If the kernel is currently
    /// occupying the worker, stop it cooperatively first and chain the app
    /// launch once the kernel worker finishes.
    func launchFromDesktop(_ app: InstalledApp) {
        desktopActive = true
        activeTaskID = app.id
        minimizedTaskID = nil
        if running || stopping {
            pendingApp = app
            stop()
            return
        }
        startApp(app)
    }

    /// Home key single tap: minimize the current task and return to desktop.
    func minimizeTask() {
        minimizedTaskID = activeTaskID
        activeTaskID = nil
        pendingApp = nil
        desktopActive = true
        stop()
        stageText = "已最小化任务"
    }

    /// Home key double tap: kill the current task (keep desktop session).
    func killTask() {
        activeTaskID = nil
        minimizedTaskID = nil
        pendingApp = nil
        desktopActive = true
        stop()
        stageText = "已关闭任务"
    }

    /// Home key long press: stop the kernel and leave the desktop.
    func stopKernelSession() {
        activeTaskID = nil
        minimizedTaskID = nil
        pendingApp = nil
        desktopActive = false
        stop()
        stageText = "内核已停止"
    }

    /// Cooperative stop: never frees guest RAM while the worker thread is
    /// still inside ry_interp_run (that would be a use-after-free crash).
    func stop() {
        guard running else { return }
        stopping = true
        running = false
        ry_engine_request_stop()
        stageText = "正在停止…"
        lastStatus = "正在停止…"
        RyLog.log("host", "stop requested at insns=\(executedInsns)")
    }

    private func finish(result: RyEngineHost.WorkerResult, epoch e: UInt64) {
        guard e == epoch else { return }
        stopping = false
        lastRC = Int(result.rc)
        lastStatus = result.label
        lastAppDiag = result.diag
        if result.rc == -7 {   /* RY_ERR_STOPPED */
            stageText = "已手动停止"
        } else if result.rc == 0 {
            stageText = "执行完成"
        } else {
            stageText = "执行中断 rc=\(result.rc)"
        }
        showScreen = true
        running = false
        pollLive()
        if let next = pendingApp {
            pendingApp = nil
            startApp(next)
        }
    }
}
