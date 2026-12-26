import UIKit
import UniformTypeIdentifiers

/// UIKit document picker, presented from the topmost view controller.
///
/// Why not SwiftUI's `.fileImporter`: on iPadOS 27 beta the SwiftUI modifier
/// opens the picker but never delivers the selection (a known real-device
/// SwiftUI bug; UIKit's UIDocumentPickerViewController is reliable).
///
/// Hardening against the recurring "pick a file, nothing happens" failure:
///   * `UIDocumentPickerDelegate` is `@MainActor` and its delegate reference is
///     WEAK — both picker and delegate are strongly retained in `sessions` until
///     a delegate callback fires (one global `retainedDelegate` was not enough:
///     a second presentation or a system dismissal could release it early).
///   * Exact ObjC selector signatures `documentPicker(_:didPickDocumentsAt:)`
///     and `documentPickerWasCancelled(_:)`; missing `controller` makes ObjC
///     runtime fail to match the method at all.
///   * Climb to the TRUE topmost presented VC; if a stale picker is already on
///     screen, dismiss it before presenting a new one (otherwise `present` is
///     silently ignored).
///   * Explicit `.formSheet` presentation style on iPad.
///   * Every presentation / callback / cancellation is logged to RyLog so a
///     beta regression is visible in the raw log instead of silent.
///   * `allowsMultipleSelection` is configurable; IPA import uses multi-select.
enum DocPicker {

    enum PickerError: LocalizedError {
        case noHost
        case cancelled
        case unreadable(String)

        var errorDescription: String? {
            switch self {
            case .noHost: return "找不到可用的视图控制器来打开文件选择器"
            case .cancelled: return "已取消选取"
            case .unreadable(let n): return "无法读取所选文件：\(n)"
            }
        }
    }

    private final class Session {
        let picker: UIDocumentPickerViewController
        let delegate: PickerDelegate
        init(picker: UIDocumentPickerViewController, delegate: PickerDelegate) {
            self.picker = picker
            self.delegate = delegate
        }
    }

    /// Strong refs keyed by picker identity. Removed only in delegate callbacks.
    private static var sessions: [ObjectIdentifier: Session] = [:]

    static func present(asCopy: Bool = false,
                        allowsMultipleSelection: Bool = true,
                        completion: @escaping (Result<[URL], Error>) -> Void) {
        DispatchQueue.main.async {
            presentNow(asCopy: asCopy,
                       allowsMultipleSelection: allowsMultipleSelection,
                       completion: completion)
        }
    }

    private static func presentNow(asCopy: Bool,
                                   allowsMultipleSelection: Bool,
                                   completion: @escaping (Result<[URL], Error>) -> Void) {
        guard let host = topViewController() else {
            RyLog.log("picker", "no host view controller", level: .error)
            completion(.failure(PickerError.noHost))
            return
        }

        // If a stale picker is still on screen, presenting onto its presenter
        // silently fails on iPadOS. Dismiss it once and retry.
        if let stale = host as? UIDocumentPickerViewController {
            sessions.removeValue(forKey: ObjectIdentifier(stale))
            stale.dismiss(animated: false) {
                presentNow(asCopy: asCopy,
                           allowsMultipleSelection: allowsMultipleSelection,
                           completion: completion)
            }
            return
        }

        let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.item],
                                                    asCopy: asCopy)
        picker.allowsMultipleSelection = allowsMultipleSelection
        picker.shouldShowFileExtensions = true
        picker.modalPresentationStyle = .formSheet

        let delegate = PickerDelegate { result in
            sessions.removeValue(forKey: ObjectIdentifier(picker))
            completion(result)
        }
        let session = Session(picker: picker, delegate: delegate)
        sessions[ObjectIdentifier(picker)] = session
        picker.delegate = delegate

        RyLog.log("picker", "present asCopy=\(asCopy) multi=\(allowsMultipleSelection) "
                            + "style=formSheet host=\(type(of: host)) active=\(sessions.count)")
        host.present(picker, animated: true)
    }

    /// Climb every window of every scene to the absolute topmost presented VC.
    static func topViewController() -> UIViewController? {
        let windows = UIApplication.shared.connectedScenes
            .compactMap { $0 as? UIWindowScene }
            .flatMap { $0.windows }
            .sorted { a, b in
                if a.isKeyWindow != b.isKeyWindow { return a.isKeyWindow && !b.isKeyWindow }
                return a.windowLevel < b.windowLevel
            }
        for w in windows {
            guard !w.isHidden, w.alpha > 0.01 else { continue }
            var vc = w.rootViewController
            while let presented = vc?.presentedViewController { vc = presented }
            if let vc, vc.view.window != nil { return vc }
        }
        return windows.first?.rootViewController
    }
}

/// Exact UIDocumentPickerDelegate ObjC signatures, plus the deprecated single
/// callback as a fallback for early betas that still emit it.
private final class PickerDelegate: NSObject, UIDocumentPickerDelegate {
    let finish: (Result<[URL], Error>) -> Void

    init(finish: @escaping (Result<[URL], Error>) -> Void) {
        self.finish = finish
    }

    func documentPicker(_ controller: UIDocumentPickerViewController,
                        didPickDocumentsAt urls: [URL]) {
        RyLog.log("picker", "didPickDocumentsAt count=\(urls.count) "
                            + "names=[\(urls.map { $0.lastPathComponent }.joined(separator: ", "))]")
        guard !urls.isEmpty else {
            finish(.failure(DocPicker.PickerError.cancelled))
            return
        }
        // Do not pre-check isReadableFile here: security-scoped URLs can report
        // false on beta builds even though the importer can read them after
        // startAccessingSecurityScopedResource().
        finish(.success(urls))
    }

    func documentPicker(_ controller: UIDocumentPickerViewController,
                        didPickDocumentAt url: URL) {
        RyLog.log("picker", "didPickDocumentAt \(url.lastPathComponent)")
        finish(.success([url]))
    }

    func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        RyLog.log("picker", "cancelled")
        finish(.failure(DocPicker.PickerError.cancelled))
    }
}
