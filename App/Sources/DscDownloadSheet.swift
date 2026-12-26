import SwiftUI

/// Optional sheet for fetching the externally hosted 27b2 DSC export index.
struct DscDownloadSheet: View {
    @ObservedObject var dsc = DscAssetManager.shared
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            List {
                Section {
                    VStack(alignment: .leading, spacing: 8) {
                        Label("iPadOS 27b2 系统符号", systemImage: "books.vertical.fill")
                            .font(.headline)
                            .foregroundStyle(.orange)
                        Text("为保持安装包体积，453 万个 DSC 导出符号索引（约 48 MiB）托管在 GitHub Release。下载后所有系统框架符号可直接绑定真实实现。")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                    .padding(.vertical, 6)
                }

                if dsc.downloading {
                    Section("下载进度") {
                        ProgressView(value: dsc.total > 0 ? Double(dsc.received) / Double(dsc.total) : 0)
                        HStack {
                            Text("\(dsc.received / 1024 / 1024) / \(dsc.total / 1024 / 1024) MiB")
                            Spacer()
                            Text(dsc.speedText)
                        }
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                    }
                }

                if let err = dsc.errorText {
                    Section {
                        Label(err, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(Theme.danger)
                    }
                }

                Section {
                    Button {
                        dsc.download()
                    } label: {
                        Label(dsc.downloading ? "正在下载…" : "从 GitHub 下载",
                              systemImage: "arrow.down.circle.fill")
                            .frame(maxWidth: .infinity, minHeight: 44)
                    }
                    .buttonStyle(.borderedProminent)
                    .disabled(dsc.downloading)
                } footer: {
                    Text("下载完成后自动校验大小与 SHA-256。DSC 子缓存（5.2 GB）仍需从「文件」App 复制到 RyContainer/DSC。")
                }
            }
            .navigationTitle("获取系统符号")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button(dsc.ready ? "完成" : "稍后") { dismiss() }
                }
            }
        }
    }
}
