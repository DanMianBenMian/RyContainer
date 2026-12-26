import Foundation
import CryptoKit

/// Downloads the 48 MiB RYEH0001 DSC exported-symbol index from GitHub Release
/// on first launch. All large assets (kernel, DSC subcache files, symbol index)
/// stay out of the IPA bundle; only the app body is shipped.
@MainActor
final class DscAssetManager: NSObject, ObservableObject, URLSessionDownloadDelegate {
    static let shared = DscAssetManager()

    static let indexURL = "https://github.com/DanMianBenMian/RyContainer/releases/download/dsc-symbols-27b2/dsc_exports.hash.z"
    static let expectedBytes: UInt64 = 50_356_547
    static let expectedSHA256 = "f2a63ba3f7dab2e8957af0b06d0ad66f279829543aab0ca5ab8ec254350df130"

    @Published var showPrompt = false
    @Published private(set) var downloading = false
    @Published private(set) var received: Int64 = 0
    @Published private(set) var total: Int64 = Int64(expectedBytes)
    @Published var errorText: String?
    @Published private(set) var ready = false
    @Published private(set) var subcacheCount = 0

    var indexFile: URL { RyDscHost.dscDir.appendingPathComponent("dsc_exports.hash.z") }
    private var stagingFile: URL { RyDscHost.dscDir.appendingPathComponent("dsc_exports.hash.staging") }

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
        guard let attrs = try? fm.attributesOfItem(atPath: indexFile.path),
              let size = (attrs[.size] as? NSNumber)?.uint64Value,
              size == Self.expectedBytes else {
            ready = false
            return false
        }
        ready = true
        return true
    }

    func requestIfNeeded() -> Bool {
        if check() { return false }
        showPrompt = true
        return true
    }

    func refreshSubcacheCount() {
        let fm = FileManager.default
        subcacheCount = (try? fm.contentsOfDirectory(atPath: RyDscHost.dscDir.path))?
            .filter { $0.hasPrefix("dyld_shared_cache_arm64e") }.count ?? 0
    }

    func download(then onFinish: (() -> Void)? = nil) {
        guard !downloading else { return }
        self.onFinish = onFinish
        errorText = nil
        downloading = true
        received = 0
        total = Int64(Self.expectedBytes)
        startedAt = Date()
        try? FileManager.default.createDirectory(at: RyDscHost.dscDir,
                                                  withIntermediateDirectories: true)
        try? FileManager.default.removeItem(at: stagingFile)
        task?.cancel()
        task = session.downloadTask(with: URL(string: Self.indexURL)!)
        task?.resume()
        RyLog.log("dsc", "downloading export index from \(Self.indexURL)")
    }

    func cancel() {
        task?.cancel()
        task = nil
        downloading = false
        onFinish = nil
    }

    var speedText: String {
        guard downloading, received > 0 else { return "" }
        let dt = max(0.1, Date().timeIntervalSince(startedAt))
        let bps = Double(received) / dt
        return bps > 1024 * 1024
            ? String(format: "%.1f MiB/s", bps / 1024 / 1024)
            : String(format: "%.0f KiB/s", bps / 1024)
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
        let staged = RyDscHost.dscDir.appendingPathComponent("dsc_exports.hash.staging")
        let fm = FileManager.default
        do {
            if fm.fileExists(atPath: staged.path) { try fm.removeItem(at: staged) }
            try fm.copyItem(at: location, to: staged)
        } catch {
            RyLog.log("dsc", "stage download failed: \(error)", level: .error)
            Task { @MainActor in
                self.downloading = false
                self.errorText = "读取下载文件失败：\(error.localizedDescription)"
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
                try? FileManager.default.removeItem(at: self.stagingFile)
                RyLog.log("dsc", "export index download failed: \(error)", level: .error)
            }
        }
    }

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
        if size != Self.expectedBytes {
            errorText = "符号索引大小不符：\(size) / \(Self.expectedBytes) 字节"
            try? fm.removeItem(at: staged)
            return
        }
        guard let digest = sha256File(staged), digest == Self.expectedSHA256.lowercased() else {
            errorText = "SHA-256 校验失败"
            RyLog.log("dsc", "sha256 mismatch", level: .error)
            try? fm.removeItem(at: staged)
            return
        }
        do {
            try fm.moveItem(at: staged, to: indexFile)
        } catch {
            errorText = "写入 Documents/DSC 失败：\(error.localizedDescription)"
            return
        }
        ready = true
        showPrompt = false
        errorText = nil
        received = Int64(size)
        total = Int64(size)
        RyLog.log("dsc", "export index ready: \(size) bytes")
        onFinish?()
        onFinish = nil
    }
}
