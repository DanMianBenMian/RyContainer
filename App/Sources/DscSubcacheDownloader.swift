import Foundation
import CryptoKit
import Darwin

/// Manifest published alongside the 78 split dyld_shared_cache files in
/// GitHub Release `dsc-subcache-27b2`.
struct DscSubcacheItem: Codable, Identifiable {
    let name: String
    let size: Int64
    let sha256: String
    let url: String
    var id: String { name }
}

struct DscSubcacheManifest: Codable {
    let tag: String?
    let build: String?
    let device: String?
    let fileCount: Int?
    let totalBytes: Int64?
    let files: [DscSubcacheItem]

    enum CodingKeys: String, CodingKey {
        case tag, build, device
        case fileCount = "file_count"
        case totalBytes = "total_bytes"
        case files
    }
}

/// Downloads all 27b2 DSC subcaches (4.9 GiB) from GitHub Release into
/// Documents/DSC, with byte-range resume, streaming SHA-256 verification and
/// automatic re-attach to the interpreter.
@MainActor
final class DscSubcacheManager: NSObject, ObservableObject, URLSessionDataDelegate {
    static let shared = DscSubcacheManager()
    static let manifestURL = "https://github.com/DanMianBenMian/RyContainer/releases/download/dsc-subcache-27b2/dsc_subcache_manifest.json"

    @Published private(set) var manifest: DscSubcacheManifest?
    @Published private(set) var downloading = false
    @Published private(set) var ready = false
    @Published private(set) var presentCount = 0
    @Published private(set) var completedCount = 0
    @Published private(set) var totalCount = 0
    @Published private(set) var received: Int64 = 0
    @Published private(set) var total: Int64 = 0
    @Published private(set) var overallReceived: Int64 = 0
    @Published private(set) var overallTotal: Int64 = 0
    @Published private(set) var currentName = ""
    @Published private(set) var itemSize: Int64 = 0
    @Published var errorText: String?

    var fileProgress: Double {
        guard itemSize > 0 else { return 0 }
        return min(1.0, Double(received) / Double(itemSize))
    }

    private var session: URLSession!
    private var task: URLSessionDataTask?
    private var fileHandle: FileHandle?
    private var hasher = SHA256()
    private var partURL: URL?
    private var destURL: URL?
    private var itemExpectedSha = ""
    private var fileOffset: Int64 = 0
    private var onComplete: ((Error?) -> Void)?
    private var cancelled = false
    private var startedAt = Date()
    private var lastProgressAt = Date()

    var speedText: String {
        guard downloading, received > 0 else { return "" }
        let dt = max(0.1, Date().timeIntervalSince(startedAt))
        let bps = Double(received) / dt
        return bps > 1024 * 1024
            ? String(format: "%.1f MiB/s", bps / 1024 / 1024)
            : String(format: "%.0f KiB/s", bps / 1024)
    }

    var progressText: String {
        "\(completedCount)/\(totalCount) · \(overallReceived / 1024 / 1024) / \(overallTotal / 1024 / 1024) MiB"
    }

    override init() {
        super.init()
        let cfg = URLSessionConfiguration.default
        cfg.timeoutIntervalForRequest = 120
        cfg.timeoutIntervalForResource = 3600
        cfg.urlCache = nil
        session = URLSession(configuration: cfg, delegate: self, delegateQueue: nil)
    }

    private var localManifestURL: URL {
        RyDscHost.dscDir.appendingPathComponent("dsc_subcache_manifest.json")
    }

    /// Local manifest first (offline-capable), then refresh from GitHub.
    func loadManifest() async {
        let fm = FileManager.default
        if let data = try? Data(contentsOf: localManifestURL),
           let m = try? JSONDecoder().decode(DscSubcacheManifest.self, from: data) {
            manifest = m
            refreshStatus()
        }
        guard let url = URL(string: Self.manifestURL) else { return }
        do {
            let (data, resp) = try await URLSession.shared.data(from: url)
            guard let http = resp as? HTTPURLResponse, (200..<300).contains(http.statusCode) else {
                throw NSError(domain: "DscManifest", code: (resp as? HTTPURLResponse)?.statusCode ?? -1,
                              userInfo: [NSLocalizedDescriptionKey: "manifest HTTP 状态异常"])
            }
            let m = try JSONDecoder().decode(DscSubcacheManifest.self, from: data)
            manifest = m
            try? fm.createDirectory(at: RyDscHost.dscDir, withIntermediateDirectories: true)
            try? data.write(to: localManifestURL, options: .atomic)
            refreshStatus()
            RyLog.log("dsc", "manifest loaded: \(m.files.count) files, \(m.totalBytes ?? 0) bytes")
        } catch {
            RyLog.log("dsc", "manifest fetch failed: \(error)", level: .error)
            if manifest == nil { errorText = "读取子缓存清单失败：\(error.localizedDescription)" }
        }
    }

    func refreshStatus() {
        let fm = FileManager.default
        let listed = (try? fm.contentsOfDirectory(atPath: RyDscHost.dscDir.path)) ?? []
        presentCount = listed.filter { $0.hasPrefix("dyld_shared_cache_arm64e") }.count
        guard let m = manifest, !m.files.isEmpty else {
            ready = false
            return
        }
        totalCount = m.files.count
        overallTotal = m.totalBytes ?? m.files.reduce(0) { $0 + $1.size }
        var missing: Int64 = 0
        var doneBytes: Int64 = 0
        for item in m.files {
            let p = RyDscHost.dscDir.appendingPathComponent(item.name).path
            if let attrs = try? fm.attributesOfItem(atPath: p),
               let size = (attrs[.size] as? NSNumber)?.int64Value, size == item.size {
                doneBytes += size
            } else {
                missing += 1
            }
        }
        overallReceived = doneBytes
        completedCount = m.files.count - Int(missing)
        ready = missing == 0
    }

    func start() {
        guard !downloading else { return }
        guard let m = manifest, !m.files.isEmpty else {
            errorText = "子缓存清单尚未加载"
            Task { await loadManifest() }
            return
        }
        let fm = FileManager.default
        try? fm.createDirectory(at: RyDscHost.dscDir, withIntermediateDirectories: true)
        cancelled = false
        downloading = true
        errorText = nil
        totalCount = m.files.count
        overallTotal = m.totalBytes ?? m.files.reduce(0) { $0 + $1.size }
        RyLog.log("dsc", "start subcache download: \(m.files.count) files")

        Task { @MainActor in
            var verified = 0
            for item in m.files {
                if self.cancelled { break }
                let dest = RyDscHost.dscDir.appendingPathComponent(item.name)
                if let attrs = try? fm.attributesOfItem(atPath: dest.path),
                   let size = (attrs[.size] as? NSNumber)?.int64Value, size == item.size {
                    verified += 1
                    self.completedCount = verified
                    continue
                }
                self.currentName = item.name
                self.itemSize = item.size
                self.itemExpectedSha = item.sha256.lowercased()
                self.destURL = dest
                self.received = 0
                self.total = item.size
                self.startedAt = Date()
                do {
                    try await self.downloadItem(item, to: dest)
                } catch {
                    if self.cancelled { break }
                    self.errorText = "\(item.name) 下载失败：\(error.localizedDescription)"
                    RyLog.log("dsc", "subcache \(item.name) failed: \(error)", level: .error)
                    self.downloading = false
                    return
                }
                verified += 1
                self.completedCount = verified
            }
            self.downloading = false
            self.currentName = ""
            if !self.cancelled {
                self.refreshStatus()
                if self.ready {
                    RyDscHost.attach()
                    RyLog.log("dsc", "all \(verified) subcaches ready and attached")
                }
            }
        }
    }

    func cancel() {
        cancelled = true
        task?.cancel()
        task = nil
        closeHandle()
        downloading = false
        currentName = ""
        RyLog.log("dsc", "subcache download cancelled (partial files kept for resume)")
    }

    private func closeHandle() {
        try? fileHandle?.close()
        fileHandle = nil
    }

    private func downloadItem(_ item: DscSubcacheItem, to dest: URL) async throws {
        let fm = FileManager.default
        let part = dest.deletingLastPathComponent()
            .appendingPathComponent(dest.lastPathComponent + ".part")
        var offset: Int64 = 0
        if let attrs = try? fm.attributesOfItem(atPath: part.path),
           let size = (attrs[.size] as? NSNumber)?.int64Value, size <= item.size {
            offset = size
        } else {
            try? fm.removeItem(at: part)
        }
        if !fm.fileExists(atPath: part.path) {
            fm.createFile(atPath: part.path, contents: nil)
        }
        let fh = try FileHandle(forWritingTo: part)
        try fh.seekToEnd()
        if offset > 0 {
            var h = SHA256()
            if let existing = try? Data(contentsOf: part, options: .mappedIfSafe) {
                h.update(data: existing)
            }
            hasher = h
        } else {
            hasher = SHA256()
        }
        fileHandle = fh
        partURL = part
        fileOffset = offset
        received = offset
        overallReceived = overallReceived - min(overallReceived, item.size) + offset

        // Up to 4 attempts per file; each resumes from the .part byte offset.
        for attempt in 0..<4 {
            if cancelled { throw NSError(domain: "Dsc", code: -7, userInfo: nil) }
            guard let url = URL(string: item.url) else {
                throw NSError(domain: "Dsc", code: -1, userInfo: [NSLocalizedDescriptionKey: "URL 无效"])
            }
            var req = URLRequest(url: url)
            req.timeoutInterval = 300
            if fileOffset > 0 {
                req.setValue("bytes=\(fileOffset)-", forHTTPHeaderField: "Range")
            }
            do {
                try await withCheckedThrowingContinuation { (cont: CheckedContinuation<Void, Error>) in
                    onComplete = { err in
                        if let err { cont.resume(throwing: err) }
                        else { cont.resume() }
                    }
                    task = session.dataTask(with: req)
                    task?.resume()
                }
                // Verify full file size and SHA-256.
                closeHandle()
                guard let attrs = try? fm.attributesOfItem(atPath: part.path),
                      let size = (attrs[.size] as? NSNumber)?.int64Value else {
                    throw NSError(domain: "Dsc", code: -2, userInfo: [NSLocalizedDescriptionKey: "读取分片失败"])
                }
                guard size == item.size else {
                    throw NSError(domain: "Dsc", code: -3,
                                  userInfo: [NSLocalizedDescriptionKey: "大小不符 \(size)/\(item.size)"])
                }
                let digest = hasher.finalize().map { String(format: "%02x", $0) }.joined()
                guard digest == itemExpectedSha else {
                    throw NSError(domain: "Dsc", code: -4,
                                  userInfo: [NSLocalizedDescriptionKey: "SHA-256 校验失败"])
                }
                if fm.fileExists(atPath: dest.path) { try fm.removeItem(at: dest) }
                try fm.moveItem(at: part, to: dest)
                RyLog.log("dsc", "subcache OK \(item.name) \(size) B")
                return
            } catch {
                closeHandle()
                if let e = error as? URLError, e.code == .cancelled, cancelled {
                    throw error
                }
                // Reset partial download on HTTP 200 (Range ignored) or hash/size mismatch.
                let ns = error as NSError
                if ns.domain == "Dsc" || ns.code == -5 {
                    try? fm.removeItem(at: part)
                    fileOffset = 0
                    hasher = SHA256()
                    received = 0
                }
                // Re-open the .part to resume where we left off.
                let cur = (try? fm.attributesOfItem(atPath: part.path))?[.size] as? NSNumber
                fileOffset = cur?.int64Value ?? 0
                if fileOffset > 0 {
                    let fh2 = try FileHandle(forWritingTo: part)
                    try fh2.seekToEnd()
                    fileHandle = fh2
                    var h = SHA256()
                    if let existing = try? Data(contentsOf: part, options: .mappedIfSafe) {
                        h.update(data: existing)
                    }
                    hasher = h
                }
                RyLog.log("dsc", "retry \(attempt + 1)/4 \(item.name): \(error)", level: .error)
                if attempt == 3 { throw error }
                try await Task.sleep(nanoseconds: UInt64(1_000_000_000 * (attempt + 1)))
            }
        }
    }

    // MARK: - URLSessionDataDelegate

    nonisolated func urlSession(_ session: URLSession, dataTask: URLSessionDataTask,
                                didReceive response: URLResponse,
                                completionHandler: @escaping (URLSession.ResponseDisposition) -> Void) {
        let http = response as? HTTPURLResponse
        let code = http?.statusCode ?? 0
        let isRange = code == 206
        Task { @MainActor in
            self.total = self.itemSize
            if (200..<300).contains(code) && !isRange && self.fileOffset > 0 {
                // Server ignored Range: restart this file from zero.
                self.closeHandle()
                if let part = self.partURL {
                    try? FileManager.default.removeItem(at: part)
                    FileManager.default.createFile(atPath: part.path, contents: nil)
                    self.fileHandle = try? FileHandle(forWritingTo: part)
                    self.fileOffset = 0
                    self.received = 0
                    self.hasher = SHA256()
                }
                completionHandler(.cancel)
                return
            }
            completionHandler((200..<300).contains(code) ? .allow : .cancel)
        }
    }

    nonisolated func urlSession(_ session: URLSession, dataTask: URLSessionDataTask,
                                didReceive data: Data) {
        Task { @MainActor in
            guard let fh = self.fileHandle else { return }
            do { try fh.write(contentsOf: data) }
            catch {
                RyLog.log("dsc", "part write failed: \(error)", level: .error)
                let cb = self.onComplete
                self.onComplete = nil
                self.task?.cancel()
                cb?(error)
                return
            }
            self.hasher.update(data: data)
            self.fileOffset += Int64(data.count)
            self.received = self.fileOffset
            self.overallReceived += Int64(data.count)
            let now = Date()
            if now.timeIntervalSince(self.lastProgressAt) >= 0.4 {
                self.lastProgressAt = now
                if self.itemSize > 0 {
                    RyLog.log("dsc", "subcache \(self.currentName) \(self.fileOffset * 100 / self.itemSize)%")
                }
            }
        }
    }

    nonisolated func urlSession(_ session: URLSession, task: URLSessionTask,
                                didCompleteWithError error: Error?) {
        Task { @MainActor in
            self.closeHandle()
            let cb = self.onComplete
            self.onComplete = nil
            cb?(error)
        }
    }
}
