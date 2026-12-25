import Foundation
import Combine
import Darwin

/// An imported IPA registered in GuestData/manifest.json.
struct InstalledApp: Codable, Identifiable, Equatable {
    let id: String
    let name: String
    let ipaName: String
    let size: Int64
    let installedAt: Date
}

struct FileItem: Identifiable, Equatable {
    let id: String
    let name: String
    let url: URL
    let isDirectory: Bool
    let size: Int64
}

/// Persistent guest data volume, implemented natively in the host app.
///
/// The built-in File browser and the App list live here, not inside the
/// microkernel. Every installed app gets an isolated Documents/Library pair:
///
///   Documents/GuestData/
///     manifest.json
///     System/
///     App/<app-id>/Source.ipa
///     App/<app-id>/Documents/
///     App/<app-id>/Library/
///     Library/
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
        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        root = docs.appendingPathComponent("GuestData", isDirectory: true)
        systemURL = root.appendingPathComponent("System", isDirectory: true)
        appRootURL = root.appendingPathComponent("App", isDirectory: true)
        libraryURL = root.appendingPathComponent("Library", isDirectory: true)
    }

    func mount() {
        for dir in [root, systemURL, appRootURL, libraryURL] {
            try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        }
        load()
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
        let info = IPAInfo.read(from: url)
        let appID = sanitizeID(info?.bundleID ?? "app.\(stem)")
        let displayName = info?.displayName ?? stem

        let dir = appDir(for: appID)
        do {
            try fm.createDirectory(at: dir, withIntermediateDirectories: true)
            try fm.createDirectory(at: documentsURL(for: appID), withIntermediateDirectories: true)
            try fm.createDirectory(at: libraryURL(for: appID), withIntermediateDirectories: true)
            let dest = dir.appendingPathComponent("Source.ipa")
            if fm.fileExists(atPath: dest.path) {
                try fm.removeItem(at: dest)
            }
            try fm.copyItem(at: url, to: dest)
        } catch {
            return .failure(error)
        }

        let entry = InstalledApp(id: appID, name: displayName, ipaName: url.lastPathComponent,
                                 size: fileSize, installedAt: Date())
        lock.lock()
        apps.removeAll { $0.id == appID }
        apps.insert(entry, at: 0)
        let encoded = try? JSONEncoder().encode(apps)
        lock.unlock()
        if let encoded { try? encoded.write(to: manifestURL, options: .atomic) }
        RyLog.log("vfs", "imported IPA \(url.lastPathComponent) -> \(appID) (\(displayName))")
        return .success(entry)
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

/// Minimal IPA Info.plist probe via /usr/bin/unzip (no third-party dependency).
enum IPAInfo {
    struct Plist {
        let bundleID: String?
        let displayName: String?
    }

    static func read(from ipa: URL) -> Plist? {
        let listData = runUnzip(["-Z1", ipa.path]) ?? Data()
        let list = String(data: listData, encoding: .utf8) ?? ""
        let plistEntry = list.split(separator: "\n").first {
            $0.hasPrefix("Payload/") && $0.hasSuffix(".app/Info.plist")
                && !$0.contains("/Frameworks/")
        }
        guard let entry = plistEntry else { return nil }
        guard let data = runUnzip(["-p", ipa.path, String(entry)]) else { return nil }
        guard let dict = try? PropertyListSerialization.propertyList(
                from: data, format: nil) as? [String: Any] else { return nil }
        return Plist(bundleID: dict["CFBundleIdentifier"] as? String,
                     displayName: dict["CFBundleDisplayName"] as? String
                        ?? dict["CFBundleName"] as? String)
    }

    /// `Process` (NSTask) is unavailable on iOS, so spawn /usr/bin/unzip via posix_spawn.
    private static func runUnzip(_ args: [String]) -> Data? {
        let exe = "/usr/bin/unzip"
        var argv: [UnsafeMutablePointer<CChar>?] = [strdup(exe)]
        for a in args { argv.append(strdup(a)) }
        argv.append(nil)

        var fds: [Int32] = [0, 0]
        guard pipe(&fds) == 0 else {
            for p in argv { if let p { free(p) } }
            return nil
        }
        var actions = posix_spawn_file_actions_t()
        posix_spawn_file_actions_init(&actions)
        posix_spawn_file_actions_adddup2(&actions, fds[1], 1)
        posix_spawn_file_actions_addclose(&actions, fds[0])
        posix_spawn_file_actions_addclose(&actions, fds[1])

        var pid: pid_t = 0
        let rc = posix_spawn(&pid, exe, &actions, nil, &argv, nil)
        posix_spawn_file_actions_destroy(&actions)
        close(fds[1])
        for p in argv { if let p { free(p) } }
        guard rc == 0 else { close(fds[0]); return nil }

        var data = Data()
        var buf = [UInt8](repeating: 0, count: 8192)
        while true {
            let n = read(fds[0], &buf, buf.count)
            if n <= 0 { break }
            data.append(buf, count: n)
        }
        close(fds[0])
        var status: Int32 = 0
        waitpid(pid, &status, 0)
        return status == 0 ? data : nil
    }
}
