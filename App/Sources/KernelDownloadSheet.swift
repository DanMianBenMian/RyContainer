import SwiftUI

/// Optional, dismissible sheet for fetching the externally hosted kernel.
/// It never blocks the App/File tabs: users can close it and continue browsing.
struct KernelDownloadSheet: View {
    @ObservedObject var kernel = KernelAssetManager.shared
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            List {
                Section {
                    VStack(alignment: .leading, spacing: 8) {
                        Label("iPadOS 27b2 内核", systemImage: "cpu.fill")
                            .font(.headline)
                            .foregroundStyle(.orange)
                        Text("为保持安装包体积，bootkc（约 66 MiB）托管在 GitHub Release。下载到 App 沙箱后离线可用，也可从 IPSW 提取。")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                    .padding(.vertical, 6)
                }

                if kernel.downloading {
                    Section("下载进度") {
                        ProgressView(value: kernel.total > 0 ? Double(kernel.received) / Double(kernel.total) : 0)
                        HStack {
                            Text("\(formatBytes(kernel.received)) / \(formatBytes(kernel.total))")
                            Spacer()
                            Text(kernel.speedText)
                        }
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    }
                }

                if let err = kernel.errorText {
                    Section {
                        Label(err, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(Theme.danger)
                    }
                }

                Section {
                    Button {
                        kernel.download()
                    } label: {
                        Label(kernel.downloading ? "正在下载…" : "从 GitHub 下载",
                              systemImage: "arrow.down.circle.fill")
                            .frame(maxWidth: .infinity, minHeight: 44)
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(kernel.downloading)

                    Button {
                        DocPicker.present(asCopy: false, allowsMultipleSelection: false) { result in
                            if case .success(let urls) = result, let url = urls.first {
                                kernel.installFromIPSW(from: url)
                            }
                        }
                    } label: {
                        Label("从 IPSW 提取内核", systemImage: "doc.zipper")
                            .frame(maxWidth: .infinity, minHeight: 44)
                    }
                    .buttonStyle(.bordered)
                    .disabled(kernel.downloading)
                } footer: {
                    Text("下载或提取会自动校验大小与 SHA-256，完成后可关闭此页。")
                }
            }
            .navigationTitle("获取内核")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button(kernel.ready ? "完成" : "稍后") { dismiss() }
                }
            }
        }
    }

    private func formatBytes(_ n: Int64) -> String {
        if n <= 0 { return "0 B" }
        if n < 1024 * 1024 { return String(format: "%.1f KiB", Double(n) / 1024) }
        return String(format: "%.1f MiB", Double(n) / 1024 / 1024)
    }
}
