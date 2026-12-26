import Foundation
import Combine

/// An imported IPA registered in GuestData/manifest.json.
struct InstalledApp: Codable, Identifiable, Equatable, Sendable {
    let id: String
    let name: String
    let ipaName: String
    let size: Int64
    let installedAt: Date
    let iconFile: String?
}

struct FileItem: Identifiable, Equatable, Sendable {
    let id: String
    let name: String
    let url: URL
    let isDirectory: Bool
    let size: Int64
}

/// Persistent guest data volume, now living inside the guest OS rootfs.
///
/// The full OS root is Documents/rootfs; guest user data is mounted at
/// /private/var/mobile (which this class exposes as `root`), keeping the
/// classic Apple data layout:
///
///   Documents/rootfs/private/var/mobile/
///     manifest.json
///     System/
///     App/<app-id>/Source.ipa
///     App/<app-id>/Documents/
///     App/<app-id>/Library/
///     Library/
///     Documents/
final class GuestData: ObservableObject {
    static let shared = GuestData()

    let root: URL
    let systemURL: URL
    let appRootURL: URL
    let libraryURL: URL
    var manifestURL: URL { root.appendingPathComponent("manifest.json") }

    @Published private(set) var apps: [InstalledApp] = []
    private let fm = FileManager.default
    private let lock = NSLock()

    init() {
        let rootfs = RyRootfsHost.shared
        root = rootfs.mobileURL
        systemURL = root.appendingPathComponent("System", isDirectory: true)
        appRootURL = rootfs.appRootURL
        libraryURL = rootfs.libraryURL
    }

    func mount() {
        RyRootfsHost.shared.mount()
        for dir in [root, systemURL, appRootURL, libraryURL, rootfsDocumentsURL] {
            try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }
        load()
    }

    private var rootfsDocumentsURL: URL {
        RyRootfsHost.shared.documentsURL
    }

    func load() {
        lock.lock(); defer { lock.unlock() }
        guard let data = try? Data(contentsOf: manifestURL),
              let decoded = try? JSONDecoder().decode([InstalledApp].self, from: data) else {
            apps = []
            return
        }
        apps = decoded.filter { fm.fileExists(atPath: appDir(for: $0.id).path) }
    }

    func save() {
        lock.lock(); defer { lock.unlock() }
        guard let data = try? JSONEncoder().encode(apps) else { return }
        try? data.write(to: manifestURL, options: .atomic)
    }

    // MARK: - App lifecycle

    func appDir(for appID: String) -> URL {
        appRootURL.appendingPathComponent(appID, isDirectory: true)
    }

    func documentsURL(for appID: String) -> URL {
        appDir(for: appID).appendingPathComponent("Documents", isDirectory: true)
    }

    func libraryURL(for appID: String) -> URL {
        appDir(for: appID).appendingPathComponent("Library", isDirectory: true)
    }

    @discardableResult
    func importIPA(from url: URL) -> Result<InstalledApp, Error> {
        let accessed = url.startAccessingSecurityScopedResource()
        defer { if accessed { url.stopAccessingSecurityScopedResource() } }

        let attrs = try? fm.attributesOfItem(atPath: url.path)
        let fileSize = (attrs?[.size] as? NSNumber)?.int64Value ?? 0
        let stem = url.deletingPathExtension().lastPathComponent
        // App identity comes from the IPA filename (stable across renames of
        // the display name); CFBundleDisplayName and the icon come from Info.plist.
        let appID = sanitizeID("app.\(stem)")
        var displayName = stem
        var iconFile: String? = nil
        var pendingIcon: Data? = nil

        // Memory-map the IPA once so metadata and icon extraction only touch
        // the few small ZIP entries they need, even for 300+ MB IPAs.
        let mapped = try? Data(contentsOf: url, options: .mappedIfSafe)
        mapped?.withUnsafeBytes { raw in
            guard let base = raw.baseAddress, raw.count > 0 else { return }
            let length = UInt64(raw.count)
            var nameBuf = [CChar](repeating: 0, count: 256)
            var idBuf = [CChar](repeating: 0, count: 256)
            let metaRC = nameBuf.withUnsafeMutableBufferPointer { np in
                idBuf.withUnsafeMutableBufferPointer { ip in
                    ry_app_meta_from_ipa(base, length, np.baseAddress, np.count,
                                         ip.baseAddress, ip.count)
                }
            }
            if metaRC == 0 {
                let decoded = String(cString: nameBuf)
                if !decoded.isEmpty { displayName = decoded }
            }
            var pngOut: UnsafeMutablePointer<UInt8>? = nil
            var pngLen: UInt64 = 0
            var iconName = [CChar](repeating: 0, count: 128)
            let iconRC = iconName.withUnsafeMutableBufferPointer { np in
                ry_app_icon_from_ipa(base, length, &pngOut, &pngLen, np.baseAddress, np.count)
            }
            defer { if let p = pngOut { free(p) } }
            if iconRC == 0, let p = pngOut, pngLen > 32, pngLen < 16 * 1024 * 1024 {
                iconFile = "Icon.png"
                pendingIcon = Data(bytes: p, count: Int(pngLen))
            }
        }

        let dir = appDir(for: appID)
        do {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true)
            try fm.createDirectory(at: documentsURL(for: appID), withIntermediateDirectories: true)
            try fm.createDirectory(at: libraryURL(for: appID), withIntermediateDirectories: true)
            if let iconFile, let pendingIcon {
                try pendingIcon.write(to: dir.appendingPathComponent(iconFile), options: .atomic)
            }
            let dest = dir.appendingPathComponent("Source.ipa")
            if fm.fileExists(atPath: dest.path) {
                try fm.removeItem(at: dest)
            }
            try fm.copyItem(at: url, to: dest)
        } catch {
            return .failure(error)
        }

        let entry = InstalledApp(id: appID, name: displayName, ipaName: url.lastPathComponent,
                                 size: fileSize, installedAt: Date(), iconFile: iconFile)
        lock.lock()
        apps.removeAll { $0.id == appID }
        apps.insert(entry, at: 0)
        let encoded = try? JSONEncoder().encode(apps)
        lock.unlock()
        if let encoded { try? encoded.write(to: manifestURL, options: .atomic) }
        RyLog.log("vfs", "imported IPA \(url.lastPathComponent) -> \(appID) (\(displayName)) icon=\(iconFile ?? "none")")
        return .success(entry)
    }

    func iconURL(for app: InstalledApp) -> URL? {
        guard let iconFile = app.iconFile else { return nil }
        return appDir(for: app.id).appendingPathComponent(iconFile)
    }

    func removeApp(_ app: InstalledApp) {
        lock.lock()
        apps.removeAll { $0.id == app.id }
        let encoded = try? JSONEncoder().encode(apps)
        lock.unlock()
        try? fm.removeItem(at: appDir(for: app.id))
        if let encoded { try? encoded.write(to: manifestURL, options: .atomic) }
        RyLog.log("vfs", "removed app \(app.id)")
    }

    private func sanitizeID(_ raw: String) -> String {
        let allowed = raw.unicodeScalars.filter {
            CharacterSet.alphanumerics.contains($0) || $0 == "." || $0 == "-" || $0 == "_"
        }
        let s = String(String.UnicodeScalarView(allowed))
        return s.isEmpty ? "app.unknown" : s
    }

    // MARK: - Native file browser

    func list(_ dir: URL) -> [FileItem] {
        guard let entries = try? fm.contentsOfDirectory(at: dir,
                includingPropertiesForKeys: [.isDirectoryKey, .fileSizeKey],
                options: [.skipsHiddenFiles]) else { return [] }
        return entries.map { u in
            let vals = try? u.resourceValues(forKeys: [.isDirectoryKey, .fileSizeKey])
            return FileItem(id: u.path, name: u.lastPathComponent, url: u,
                            isDirectory: vals?.isDirectory ?? false,
                            size: Int64(vals?.fileSize ?? 0))
        }.sorted { a, b in
            if a.isDirectory != b.isDirectory { return a.isDirectory }
            return a.name.localizedCaseInsensitiveCompare(b.name) == .orderedAscending
        }
    }

    func makeFolder(in dir: URL, named name: String) -> Bool {
        let safe = name.trimmingCharacters(in: .whitespacesAndNewlines)
        guard !safe.isEmpty, !safe.contains("/"), !safe.contains("..") else { return false }
        do {
            try fm.createDirectory(at: dir.appendingPathComponent(safe, isDirectory: true),
                                   withIntermediateDirectories: false)
            return true
        } catch { return false }
    }

    func delete(_ item: FileItem) -> Bool {
        guard item.url.path.hasPrefix(root.path) else { return false }
        do { try fm.removeItem(at: item.url); return true }
        catch { return false }
    }
}
