import Foundation
import Darwin

/// The guest OS root filesystem, mounted at the host app's Documents/rootfs.
///
/// Guest "/" maps 1:1 to this directory. All canonicalisation, virtual
/// symlinks (/var, /tmp, /etc) and devfs/procfs synthesis happen in C
/// (ry_rootfs.c); this class supplies the low-level POSIX host backend and
/// bootstraps a real Apple-style directory tree with persistent config files.
///
///   Documents/rootfs/
///     private/etc/{os-release,hosts,passwd,group,rc.conf,motd}
///     private/var/{log/system.log,mobile/{Documents,Library,App,...}}
///     System/Library/{Frameworks,CoreServices,Caches/com.apple.dyld,...}
///     usr/{bin,sbin,lib,libexec,include,share,local}
///     bin sbin Library Applications Developer dev proc mnt boot opt
final class RyRootfsHost {
    static let shared = RyRootfsHost()

    let root: URL
    let mobileURL: URL
    let systemURL: URL
    let appRootURL: URL
    let libraryURL: URL
    let documentsURL: URL
    let logURL: URL

    private let fm = FileManager.default
    private var installed = false

    init() {
        let docs = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
        root = docs.appendingPathComponent("rootfs", isDirectory: true)
        mobileURL = root.appendingPathComponent("private/var/mobile", isDirectory: true)
        systemURL = root.appendingPathComponent("System", isDirectory: true)
        appRootURL = mobileURL.appendingPathComponent("App", isDirectory: true)
        libraryURL = mobileURL.appendingPathComponent("Library", isDirectory: true)
        documentsURL = mobileURL.appendingPathComponent("Documents", isDirectory: true)
        logURL = root.appendingPathComponent("private/var/log", isDirectory: true)
    }

    /// Prepare the rootfs tree and migrate legacy GuestData if present.
    func mount() {
        try? fm.createDirectory(at: root, withIntermediateDirectories: true)
        migrateLegacyGuestData()
        installBackend()
        let rc = ry_engine_mount_rootfs()
        RyLog.log("rootfs", "mount rc=\(rc) root=\(root.path)")
    }

    /// Call before ry_engine_init() so the C engine mounts rootfs during init.
    func installBackend() {
        guard !installed else { return }
        var host = RyVfsHost()
        host.ctx = Unmanaged.passUnretained(self).toOpaque()
        host.open = RyRootfsHost.cOpen
        host.close = RyRootfsHost.cClose
        host.read = RyRootfsHost.cRead
        host.write = RyRootfsHost.cWrite
        host.stat = RyRootfsHost.cStat
        host.mkdir = RyRootfsHost.cMkdir
        host.unlink = RyRootfsHost.cUnlink
        host.list = RyRootfsHost.cList
        ry_engine_set_vfs_host(&host)
        installed = true
    }

    private func migrateLegacyGuestData() {
        let legacy = fm.urls(for: .documentDirectory, in: .userDomainMask)[0]
            .appendingPathComponent("GuestData", isDirectory: true)
        guard fm.fileExists(atPath: legacy.path), !fm.fileExists(atPath: mobileURL.path) else { return }
        do {
            try fm.createDirectory(at: mobileURL.deletingLastPathComponent(),
                                   withIntermediateDirectories: true)
            try fm.moveItem(at: legacy, to: mobileURL)
            RyLog.log("rootfs", "migrated legacy GuestData -> \(mobileURL.path)")
        } catch {
            RyLog.log("rootfs", "legacy migration failed: \(error.localizedDescription)", level: .error)
        }
    }

    /// Resolve a canonicalised relative guest path to a host path, confined to root.
    private func hostPath(_ path: UnsafePointer<CChar>?, _ len: UInt64) -> String? {
        guard let path, len > 0, len < 4096 else { return nil }
        let bytes = UnsafeBufferPointer(start: path, count: Int(len)).map { UInt8(bitPattern: $0) }
        guard let rel = String(bytes: bytes, encoding: .utf8),
              !rel.isEmpty, !rel.hasPrefix("/"), !rel.contains(".."),
              !rel.contains("\0") else { return nil }
        let url = root.appendingPathComponent(rel)
        guard url.path.hasPrefix(root.path + "/") else { return nil }
        return url.path
    }

    private func hostPath(_ cstr: UnsafePointer<CChar>?) -> String? {
        guard let cstr else { return nil }
        return hostPath(cstr, UInt64(strlen(cstr)))
    }

    private static func ctxHost(_ ctx: UnsafeMutableRawPointer?) -> RyRootfsHost? {
        guard let ctx else { return nil }
        return Unmanaged<RyRootfsHost>.fromOpaque(ctx).takeUnretainedValue()
    }

    // MARK: - C callbacks

    private static let cOpen: @convention(c) (
        UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UInt32,
        UnsafeMutablePointer<UInt64>?
    ) -> Int32 = { ctx, path, flags, outLen in
        guard let host = ctxHost(ctx), let p = host.hostPath(path) else { return Int32(RY_VFS_ERR_PATH) }
        var oflags: Int32 = 0
        let acc = flags & 3
        if acc == 1 { oflags |= O_WRONLY }
        else if acc == 2 { oflags |= O_RDWR }
        else { oflags |= O_RDONLY }
        if flags & UInt32(RY_VFS_F_CREATE) != 0 { oflags |= O_CREAT }
        if flags & UInt32(RY_VFS_F_APPEND) != 0 { oflags |= O_APPEND }
        if flags & UInt32(RY_VFS_F_TRUNC) != 0 { oflags |= O_TRUNC }
        let fd = Darwin.open(p, oflags, 0o644)
        if fd < 0 { return Int32(RY_VFS_ERR_NOENT) }
        if let outLen {
            var st = stat()
            if Darwin.fstat(fd, &st) == 0 { outLen.pointee = UInt64(st.st_size) }
            else { outLen.pointee = 0 }
        }
        return fd
    }

    private static let cClose: @convention(c) (UnsafeMutableRawPointer?, Int32) -> Int32 = { _, fd in
        Darwin.close(fd) == 0 ? Int32(RY_VFS_OK) : Int32(RY_VFS_ERR_IO)
    }

    private static let cRead: @convention(c) (
        UnsafeMutableRawPointer?, Int32, UnsafeMutableRawPointer?, UInt64
    ) -> Int64 = { _, fd, buf, cap in
        guard let buf, cap > 0, cap < (1 << 30) else { return Int64(RY_VFS_ERR_IO) }
        return Int64(Darwin.read(fd, buf, Int(cap)))
    }

    private static let cWrite: @convention(c) (
        UnsafeMutableRawPointer?, Int32, UnsafeRawPointer?, UInt64
    ) -> Int64 = { _, fd, buf, len in
        guard let buf, len > 0, len < (1 << 30) else { return Int64(RY_VFS_ERR_IO) }
        return Int64(Darwin.write(fd, buf, Int(len)))
    }

    private static let cStat: @convention(c) (
        UnsafeMutableRawPointer?, UnsafePointer<CChar>?, UnsafeMutablePointer<RyVfsStat>?
    ) -> Int32 = { ctx, path, out in
        guard let host = ctxHost(ctx), let p = host.hostPath(path), let out else {
            return Int32(RY_VFS_ERR_PATH)
        }
        guard let attrs = try? host.fm.attributesOfItem(atPath: p) else {
            return Int32(RY_VFS_ERR_NOENT)
        }
        let size = (attrs[.size] as? NSNumber)?.uint64Value ?? 0
        let mtime = UInt64((attrs[.modificationDate] as? Date)?.timeIntervalSince1970 ?? 0)
        let isDir = (attrs[.type] as? FileAttributeType) == .typeDirectory
        out.pointee = RyVfsStat(size: size, is_dir: isDir ? 1 : 0, mtime: mtime)
        return Int32(RY_VFS_OK)
    }

    private static let cMkdir: @convention(c) (
        UnsafeMutableRawPointer?, UnsafePointer<CChar>?
    ) -> Int32 = { ctx, path in
        guard let host = ctxHost(ctx) else { return Int32(RY_VFS_ERR_PATH) }
        let p: String
        if let path, path.pointee == 0 { p = host.root.path }
        else if let q = host.hostPath(path) { p = q }
        else { return Int32(RY_VFS_ERR_PATH) }
        do {
            try host.fm.createDirectory(atPath: p, withIntermediateDirectories: false)
            return Int32(RY_VFS_OK)
        } catch {
            let attrs = try? host.fm.attributesOfItem(atPath: p)
            if (attrs?[.type] as? FileAttributeType) == .typeDirectory {
                return Int32(RY_VFS_ERR_EXIST)
            }
            return Int32(RY_VFS_ERR_IO)
        }
    }

    private static let cUnlink: @convention(c) (
        UnsafeMutableRawPointer?, UnsafePointer<CChar>?
    ) -> Int32 = { ctx, path in
        guard let host = ctxHost(ctx), let p = host.hostPath(path) else { return Int32(RY_VFS_ERR_PATH) }
        if Darwin.unlink(p) == 0 || Darwin.rmdir(p) == 0 { return Int32(RY_VFS_OK) }
        return Int32(RY_VFS_ERR_NOENT)
    }

    private static let cList: @convention(c) (
        UnsafeMutableRawPointer?, UnsafePointer<CChar>?,
        UnsafeMutablePointer<RyVfsEntry>?, UInt32
    ) -> Int32 = { ctx, path, out, cap in
        guard let host = ctxHost(ctx), let out, cap > 0 else { return Int32(RY_VFS_ERR_PATH) }
        let base: String
        if let p = host.hostPath(path) { base = p }
        else if path != nil && path!.pointee == 0 { base = host.root.path }
        else { return Int32(RY_VFS_ERR_PATH) }
        guard let names = try? host.fm.contentsOfDirectory(atPath: base) else {
            return Int32(RY_VFS_ERR_NOENT)
        }
        var count: Int32 = 0
        for name in names.sorted() where count < Int32(cap) {
            let idx = Int(count)
            let child = (base as NSString).appendingPathComponent(name)
            let attrs = try? host.fm.attributesOfItem(atPath: child)
            let isDir = (attrs?[.type] as? FileAttributeType) == .typeDirectory
            let size = (attrs?[.size] as? NSNumber)?.uint64Value ?? 0
            memset(&out[idx], 0, MemoryLayout<RyVfsEntry>.size)
            out[idx].is_dir = isDir ? 1 : 0
            out[idx].size = size
            withUnsafeMutablePointer(to: &out[idx].name) { ptr in
                let dst = UnsafeMutableRawPointer(ptr).assumingMemoryBound(to: CChar.self)
                let bytes = Array(name.utf8.prefix(127))
                for i in 0..<bytes.count { dst[i] = CChar(bitPattern: bytes[i]) }
                dst[bytes.count] = 0
            }
            count += 1
        }
        return count
    }
}
