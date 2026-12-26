import Foundation
import Darwin

/// Attaches the local iPadOS 27b2 split dyld_shared_cache (77 mapped subcaches,
/// 4620 images, 5.23 GiB) and the compact exported-symbol hash index to the
/// interpreter's 12 GiB sparse guest address space.
///
/// DSC files live in Documents/DSC/ (copied from the IPSW via Files.app).
/// The compressed export index (RYEH0001) is bundled in the app or placed in
/// Documents/DSC/dsc_exports.hash.z.
enum RyDscHost {
    private static let lock = NSLock()
    private static var handles: [FileHandle] = []

    static var dscDir: URL {
        let docs = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask)[0]
        return docs.appendingPathComponent("DSC", isDirectory: true)
    }

    private static let readFile: @convention(c) (
        UnsafeMutableRawPointer?, UInt32, UInt64, UnsafeMutableRawPointer?, UInt32
    ) -> Int32 = { _, fileIndex, offset, buf, len in
        guard let buf, len > 0 else { return 0 }
        lock.lock()
        guard Int(fileIndex) < handles.count else { lock.unlock(); return 0 }
        let fh = handles[Int(fileIndex)]
        lock.unlock()
        do {
            try fh.seek(toFileOffset: offset)
            guard let data = try fh.read(upToCount: Int(len)), data.count == Int(len) else {
                return 0
            }
            data.withUnsafeBytes { raw in
                if let base = raw.baseAddress { memcpy(buf, base, Int(len)) }
            }
            return 1
        } catch {
            return 0
        }
    }

    /// Inflate a zlib stream using the system zlib linked via -lz.
    private static func inflateZlib(_ src: Data) -> Data? {
        let dstCapacity = 64 * 1024 * 1024
        var dst = [UInt8](repeating: 0, count: dstCapacity)
        var dstLen: uLongf = uLongf(dstCapacity)
        let rc = src.withUnsafeBytes { s -> Int32 in
            guard let srcPtr = s.baseAddress else { return -1 }
            return dst.withUnsafeMutableBytes { d in
                uncompress(d.baseAddress!.assumingMemoryBound(to: Bytef.self),
                           &dstLen,
                           srcPtr.assumingMemoryBound(to: Bytef.self),
                           uLong(src.count))
            }
        }
        guard rc == Z_OK else {
            RyLog.log("dsc", "inflate failed rc=\(rc)", level: .error)
            return nil
        }
        return Data(bytes: dst, count: Int(dstLen))
    }

    static func attach() {
        lock.lock()
        for h in handles { try? h.close() }
        handles.removeAll()
        lock.unlock()

        let fm = FileManager.default
        guard let entries = try? fm.contentsOfDirectory(at: dscDir,
                includingPropertiesForKeys: [.fileSizeKey], options: [.skipsHiddenFiles]) else {
            RyLog.log("dsc", "Documents/DSC/ not present; running without system frameworks")
            return
        }
        let subcaches = entries
            .filter { $0.lastPathComponent.hasPrefix("dyld_shared_cache_arm64e") }
            .sorted { $0.lastPathComponent < $1.lastPathComponent }
        guard !subcaches.isEmpty else {
            RyLog.log("dsc", "no dyld_shared_cache_arm64e* files in Documents/DSC/")
            return
        }
        var opened: [FileHandle] = []
        for url in subcaches {
            guard let fh = try? FileHandle(forReadingFrom: url) else { continue }
            opened.append(fh)
        }
        lock.lock()
        handles = opened
        lock.unlock()

        let rc = ry_engine_attach_dsc(readFile, nil, UInt32(opened.count))
        if rc != 0 {
            RyLog.log("dsc", "attach failed rc=\(rc) files=\(opened.count)", level: .error)
            return
        }
        RyLog.log("dsc", "attached \(opened.count) subcaches, \(ry_engine_dsc_images()) images")

        // Load the compact exported-symbol hash table (all 4.53M DSC exports).
        let candidates = [
            dscDir.appendingPathComponent("dsc_exports.hash.z"),
            Bundle.main.url(forResource: "dsc_exports.hash", withExtension: "z",
                            subdirectory: "Assets"),
            Bundle.main.url(forResource: "dsc_exports.hash", withExtension: "z")
        ].compactMap { $0 }
        guard let zurl = candidates.first(where: { fm.fileExists(atPath: $0.path) }) else {
            RyLog.log("dsc", "dsc_exports.hash.z missing; binds will fall back to host thunks",
                      level: .error)
            return
        }
        guard let zdata = try? Data(contentsOf: zurl, options: .mappedIfSafe),
              let raw = inflateZlib(zdata) else {
            RyLog.log("dsc", "failed to inflate \(zurl.lastPathComponent)", level: .error)
            return
        }
        let n = raw.withUnsafeBytes { ptr -> Int32 in
            guard let base = ptr.baseAddress else { return -1 }
            return ry_engine_load_dsc_exports(base.assumingMemoryBound(to: UInt8.self),
                                              UInt32(raw.count))
        }
        if n > 0 {
            RyLog.log("dsc", "export index loaded: \(n) symbols")
        } else {
            RyLog.log("dsc", "export index load failed rc=\(n)", level: .error)
        }
    }
}
