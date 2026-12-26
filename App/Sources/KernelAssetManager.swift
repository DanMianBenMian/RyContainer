import Foundation
import CryptoKit

/// Downloads the 66 MiB bootkc on first launch instead of embedding it in the
/// IPA. The release asset is verified by size and SHA-256 before it is moved
/// into Documents/bootkc. Users can alternatively extract bootkc from an IPSW.
@MainActor
final class KernelAssetManager: NSObject, ObservableObject, URLSessionDownloadDelegate {
    static let shared = KernelAssetManager()

    static let kernelURL = "https://github.com/DanMianBenMian/RyContainer/releases/download/kernel-27b2/bootkc"
    static let expectedBytes: UInt64 = 68_239_360
    static let expectedSHA256 = "2c129bf5816dc52597ce73d625490226926a5ca71ba2a005cbeafcc2ae506ee8"

    @Published var showPrompt = false
    @Published private(set) var downloading = false
    @Published private(set) var received: Int64 = 0
    @Published private(set) var total: Int64 = 0
    @Published var errorText: String?
    @Published private(set) var ready = false

    var kernelURLFile: URL { RyLog.documentsURL.appendingPathComponent("bootkc") }
    private var stagingURLFile: URL { RyLog.documentsURL.appendingPathComponent("bootkc.staging") }

    private var session: URLSession!
    private var task: URLSessionDownloadTask?
    private var onFinish: (() -> Void)?
    private var startedAt = Date()

    override init() {
        super.init()
        let cfg = URLSessionConfiguration.default
        cfg.timeoutIntervalForRequest = 60
        cfg.timeoutIntervalForResource = 1800
        session = URLSession(configuration: cfg, delegate: self, delegateQueue: nil)
    }

    @discardableResult
    func check() -> Bool {
        let fm = FileManager.default
        guard let attrs = try? fm.attributesOfItem(atPath: kernelURLFile.path),
              let size = attrs[.size] as? NSNumber else {
            ready = false
            return false
        }
        let ok = size.uint64Value > 10 * 1024 * 1024 &&
                 (Self.expectedBytes == 0 || size.uint64Value == Self.expectedBytes)
        ready = ok
        return ok
    }

    func requestIfNeeded() -> Bool {
        if check() { return false }
        showPrompt = true
        return true
    }

    func download(then onFinish: (() -> Void)? = nil) {
        guard !downloading else { return }
        self.onFinish = onFinish
        errorText = nil
        downloading = true
        received = 0
        total = Int64(Self.expectedBytes)
        startedAt = Date()
        task?.cancel()
        try? FileManager.default.removeItem(at: stagingURLFile)
        task = session.downloadTask(with: URL(string: Self.kernelURL)!)
        task?.resume()
        RyLog.log("kernel", "downloading bootkc from \(Self.kernelURL)")
    }

    func cancel() {
        task?.cancel()
        task = nil
        downloading = false
        onFinish = nil
    }

    func installFromIPSW(from url: URL) {
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        let out = kernelURLFile
        var outSize: UInt64 = 0
        var detail = [CChar](repeating: 0, count: 256)
        let rc = url.path.withCString { ipsw in
            out.path.withCString { dst in
                detail.withUnsafeMutableBufferPointer { dp in
                    ry_ipsw_extract_bootkc(ipsw, dst, &outSize, dp.baseAddress, dp.count)
                }
            }
        }
        let msg = detail.withUnsafeBufferPointer { String(cString: $0.baseAddress!) }
        if rc == 0 && outSize > 10 * 1024 * 1024 {
            ready = true
            showPrompt = false
            errorText = nil
            RyLog.log("kernel", "extracted bootkc \(outSize) bytes from IPSW")
            onFinish?()
            onFinish = nil
        } else {
            errorText = "IPSW 提取内核失败 rc=\(rc)：\(msg)"
            RyLog.log("kernel", "IPSW extract failed rc=\(rc) \(msg)", level: .error)
        }
    }

    var speedText: String {
        guard downloading, received > 0 else { return "" }
        let dt = max(0.1, Date().timeIntervalSince(startedAt))
        let bps = Double(received) / dt
        if bps > 1024 * 1024 {
            return String(format: "%.1f MiB/s", bps / 1024 / 1024)
        }
        return String(format: "%.0f KiB/s", bps / 1024)
    }

    // MARK: - URLSessionDownloadDelegate

    nonisolated func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask,
                                didWriteData bytesWritten: Int64, totalBytesWritten: Int64,
                                totalBytesExpectedToWrite: Int64) {
        Task { @MainActor in
            self.received = totalBytesWritten
            if totalBytesExpectedToWrite > 0 { self.total = totalBytesExpectedToWrite }
        }
    }

    nonisolated func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask,
                                didFinishDownloadingTo location: URL) {
        // URLSession deletes `location` as soon as this delegate returns.
        // Copy it SYNCHRONOUSLY here — hopping through Task { @MainActor }
        // first made the temp file disappear before we could read it, producing
        // "读取下载文件失败" after the progress bar completed.
        let staged = RyLog.documentsURL.appendingPathComponent("bootkc.staging")
        let fm = FileManager.default
        var ok = false
        do {
            if fm.fileExists(atPath: staged.path) { try fm.removeItem(at: staged) }
            try fm.copyItem(at: location, to: staged)
            ok = true
        } catch {
            RyLog.log("kernel", "stage download failed: \(error)", level: .error)
            let msg = "读取下载文件失败：\(error.localizedDescription)"
            Task { @MainActor in
                self.downloading = false
                self.errorText = msg
            }
            return
        }
        Task { @MainActor in self.finishDownload(at: staged) }
    }

    nonisolated func urlSession(_ session: URLSession, task: URLSessionTask,
                                didCompleteWithError error: Error?) {
        Task { @MainActor in
            if let error {
                self.downloading = false
                self.errorText = "下载失败：\(error.localizedDescription)"
                try? FileManager.default.removeItem(at: self.stagingURLFile)
                RyLog.log("kernel", "bootkc download failed: \(error)", level: .error)
            }
        }
    }

    /// Streams SHA-256 from disk so a 66 MiB kernel never needs a full in-memory
    /// Data buffer (which can fail under memory pressure on iPad).
    private nonisolated func sha256File(_ url: URL) -> String? {
        guard let handle = FileHandle(forReadingAtPath: url.path) else { return nil }
        defer { try? handle.close() }
        var hasher = SHA256()
        while true {
            guard let chunk = try? handle.read(upToCount: 1 << 20), !chunk.isEmpty else { break }
            hasher.update(data: chunk)
        }
        return hasher.finalize().map { String(format: "%02x", $0) }.joined()
    }

    private func finishDownload(at staged: URL) {
        defer { downloading = false }
        let fm = FileManager.default
        guard let attrs = try? fm.attributesOfItem(atPath: staged.path),
              let size = (attrs[.size] as? NSNumber)?.uint64Value, size > 0 else {
            errorText = "读取下载文件失败"
            try? fm.removeItem(at: staged)
            return
        }
        RyLog.log("kernel", "staged \(size) bytes, verifying")
        if Self.expectedBytes != 0 && size != Self.expectedBytes {
            errorText = "内核大小不符：\(size) / \(Self.expectedBytes) 字节"
            try? fm.removeItem(at: staged)
            return
        }
        if !Self.expectedSHA256.isEmpty {
            guard let digest = sha256File(staged) else {
                errorText = "计算 SHA-256 失败"
                try? fm.removeItem(at: staged)
                return
            }
            if digest != Self.expectedSHA256.lowercased() {
                errorText = "SHA-256 校验失败"
                RyLog.log("kernel", "sha256 mismatch \(digest)", level: .error)
                try? fm.removeItem(at: staged)
                return
            }
        }
        let dst = kernelURLFile
        try? fm.removeItem(at: dst)
        do {
            try fm.moveItem(at: staged, to: dst)
        } catch {
            errorText = "写入 Documents/bootkc 失败：\(error.localizedDescription)"
            return
        }
        ready = true
        showPrompt = false
        errorText = nil
        received = Int64(size)
        total = Int64(size)
        RyLog.log("kernel", "bootkc ready: \(size) bytes, sha256=\(Self.expectedSHA256)")
        onFinish?()
        onFinish = nil
    }
}
