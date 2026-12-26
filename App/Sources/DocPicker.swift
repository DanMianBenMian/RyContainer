import UIKit
import UniformTypeIdentifiers

/// UIKit document picker for importing IPA files.
///
/// iOS/iPadOS 26/27 submit-step hardening:
///   * `asCopy: true` (import mode). On beta 27 the `asCopy: false` + `[.item]`
///     combination can grey out or silently swallow the "Open/Choose" submit
///     button. Import mode gives plain local URLs with no security-scope dance;
///     an IPA is far smaller than an IPSW so a system copy is fine.
///   * Exact `.ipa` content type via `UTType.types(tag: "ipa", ...)` instead of
///     the catch-all `.item`, so the picker knows exactly what is selectable.
///   * `UIDocumentPickerDelegate` is `@MainActor` and its delegate reference is
///     WEAK — both picker and delegate are strongly retained in `sessions` and
///     released only on the NEXT runloop after `completion` returns, so UIKit's
///     dismiss transaction never loses its delegate mid-submit.
///   * Exact ObjC selector signatures (missing `controller` makes the runtime
///     fail to match the method at all).
///   * Climb to the TRUE topmost presented VC; dismiss any stale picker first.
///   * Every presentation / submit / cancellation is logged to RyLog.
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

    /// Dynamic UTI for .ipa (matches files typed as com.apple.itunes.ipa or zip).
    static let ipaContentTypes: [UTType] = {
        let types = UTType.types(tag: "ipa", tagClass: .filenameExtension, conformingTo: nil)
        return types.isEmpty ? [.item] : types
    }()

    private final class Session {
        let picker: UIDocumentPickerViewController
        let delegate: PickerDelegate
        init(picker: UIDocumentPickerViewController, delegate: PickerDelegate) {
            self.picker = picker
            self.delegate = delegate
        }
    }

    private static var sessions: [ObjectIdentifier: Session] = [:]

    static func present(asCopy: Bool = true,
                        contentTypes: [UTType] = DocPicker.ipaContentTypes,
                        allowsMultipleSelection: Bool = true,
                        completion: @escaping (Result<[URL], Error>) -> Void) {
        DispatchQueue.main.async {
            presentNow(asCopy: asCopy,
                       contentTypes: contentTypes,
                       allowsMultipleSelection: allowsMultipleSelection,
                       completion: completion)
        }
    }

    private static func presentNow(asCopy: Bool,
                                   contentTypes: [UTType],
                                   allowsMultipleSelection: Bool,
                                   completion: @escaping (Result<[URL], Error>) -> Void) {
        guard let host = topViewController() else {
            RyLog.log("picker", "no host view controller", level: .error)
            completion(.failure(PickerError.noHost))
            return
        }
        if let stale = host as? UIDocumentPickerViewController {
            sessions.removeValue(forKey: ObjectIdentifier(stale))
            stale.dismiss(animated: false) {
                presentNow(asCopy: asCopy,
                           contentTypes: contentTypes,
                           allowsMultipleSelection: allowsMultipleSelection,
                           completion: completion)
            }
            return
        }

        let picker = UIDocumentPickerViewController(forOpeningContentTypes: contentTypes,
                                                    asCopy: asCopy)
        picker.allowsMultipleSelection = allowsMultipleSelection
        picker.shouldShowFileExtensions = true
        picker.modalPresentationStyle = .formSheet

        let key = ObjectIdentifier(picker)
        let delegate = PickerDelegate { result in
            // Run the caller's import FIRST while picker+delegate are still alive,
            // then release on the next runloop so UIKit's dismiss finishes cleanly.
            completion(result)
            DispatchQueue.main.async { sessions.removeValue(forKey: key) }
        }
        let session = Session(picker: picker, delegate: delegate)
        sessions[key] = session
        picker.delegate = delegate

        RyLog.log("picker", "present asCopy=\(asCopy) multi=\(allowsMultipleSelection) "
                            + "types=\(contentTypes.map(\.identifier).joined(separator: ",")) "
                            + "host=\(type(of: host)) active=\(sessions.count)")
        host.present(picker, animated: true)
    }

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
