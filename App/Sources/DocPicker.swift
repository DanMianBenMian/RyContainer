import UIKit
import UniformTypeIdentifiers

/// UIKit document picker — copied from RyConsole's proven implementation
/// (ContainerApp/Sources/Core/Apps/DocPicker.swift) with multi-select added.
///
/// Critical lesson from RyConsole/ImportView.swift:
///   SwiftUI `.fileImporter` never delivers selections on iPadOS 27 beta, AND
///   a custom `UTType(filenameExtension: "ipa")` filter makes .ipa files
///   NON-SELECTABLE in the Files app. Use `[.item]` with `asCopy: true`, then
///   validate the extension and zip magic ourselves after selection.
enum DocPicker {

    enum PickerError: LocalizedError {
        case noHost
        case unreadable(String)
        public var errorDescription: String? {
            switch self {
            case .noHost: return "找不到可用的视图控制器来打开文件选择器"
            case .unreadable(let n): return "无法读取所选文件：\(n)"
            }
        }
    }

    /// Strong ref: UIDocumentPickerViewController holds its delegate WEAKLY.
    /// `fileprivate` (not `private`) so PickerDelegate can release it from
    /// its own callbacks.
    fileprivate static var retainedDelegate: PickerDelegate?

    /// Present the picker. `completion` runs on the main thread.
    static func present(asCopy: Bool = true,
                        allowsMultipleSelection: Bool = true,
                        completion: @escaping (Result<[URL], Error>) -> Void) {
        DispatchQueue.main.async {
            guard let host = topViewController() else {
                completion(.failure(PickerError.noHost))
                return
            }
            let picker = UIDocumentPickerViewController(forOpeningContentTypes: [.item],
                                                        asCopy: asCopy)
            picker.allowsMultipleSelection = allowsMultipleSelection
            picker.shouldShowFileExtensions = true
            let delegate = PickerDelegate(asCopy: asCopy, completion: completion)
            retainedDelegate = delegate           // keep alive across presentation
            picker.delegate = delegate
            RyLog.log("picker", "present asCopy=\(asCopy) multi=\(allowsMultipleSelection) types=.item")
            host.present(picker, animated: true)
        }
    }

    /// Walk every window of every scene, prefer the KEY one, and climb to the
    /// top-most presented controller. Guest-runtime chrome windows are skipped
    /// because their root controller is a bare pass-through VC.
    static func topViewController() -> UIViewController? {
        var windows: [UIWindow] = []
        for scene in UIApplication.shared.connectedScenes {
            guard let ws = scene as? UIWindowScene else { continue }
            windows.append(contentsOf: ws.windows)
        }
        let sorted = windows.sorted { a, b in
            if a.isKeyWindow != b.isKeyWindow { return a.isKeyWindow && !b.isKeyWindow }
            return a.windowLevel < b.windowLevel
        }
        for w in sorted {
            guard !w.isHidden, w.alpha > 0.01 else { continue }
            var vc = w.rootViewController
            while let presented = vc?.presentedViewController,
                  !(presented is UIDocumentPickerViewController) {
                vc = presented
            }
            if let vc = vc, vc.view.window != nil || vc === w.rootViewController {
                return vc
            }
        }
        return windows.first?.rootViewController
    }
}

/// UIDocumentPickerViewController delegate that forwards picked URLs.
private final class PickerDelegate: NSObject, UIDocumentPickerDelegate {
    let completion: (Result<[URL], Error>) -> Void
    let asCopy: Bool

    init(asCopy: Bool, completion: @escaping (Result<[URL], Error>) -> Void) {
        self.asCopy = asCopy
        self.completion = completion
    }

    // New (iOS 11+) API — handles both single and multiple selection.
    func documentPicker(_ controller: UIDocumentPickerViewController,
                        didPickDocumentsAt urls: [URL]) {
        RyLog.log("picker", "didPickDocumentsAt count=\(urls.count)")
        var picked: [URL] = []
        for url in urls {
            if deliver(url) { picked.append(url) }
        }
        if picked.isEmpty {
            completion(.failure(DocPicker.PickerError.unreadable("所选文件")))
        } else {
            completion(.success(picked))
        }
        DocPicker.retainedDelegate = nil
    }

    // Legacy API — implemented as well: some betas call this one instead.
    func documentPicker(_ controller: UIDocumentPickerViewController,
                        didPickDocumentAt url: URL) {
        RyLog.log("picker", "didPickDocumentAt \(url.lastPathComponent)")
        if deliver(url) {
            completion(.success([url]))
        } else {
            completion(.failure(DocPicker.PickerError.unreadable(url.lastPathComponent)))
        }
        DocPicker.retainedDelegate = nil
    }

    func documentPickerWasCancelled(_ controller: UIDocumentPickerViewController) {
        RyLog.log("picker", "cancelled")
        DocPicker.retainedDelegate = nil
    }

    private func deliver(_ url: URL) -> Bool {
        if !asCopy { _ = url.startAccessingSecurityScopedResource() }
        return FileManager.default.isReadableFile(atPath: url.path)
    }
}
