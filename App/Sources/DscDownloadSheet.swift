import SwiftUI

/// Optional sheet for fetching the externally hosted 27b2 DSC export index
/// and the 78 split dyld_shared_cache subcaches from GitHub Release.
struct DscDownloadSheet: View {
    @ObservedObject var dsc = DscAssetManager.shared
    @ObservedObject var sub = DscSubcacheManager.shared
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        NavigationStack {
            List {
                Section {
                    VStack(alignment: .leading, spacing: 8) {
                        Label("iPadOS 27b2 系统框架与符号", systemImage: "books.vertical.fill")
                            .font(.headline)
                            .foregroundStyle(.orange)
                        Text("为保持安装包体积，453 万个 DSC 导出符号索引（48 MiB）与 78 个系统子缓存（4.9 GiB）托管在 GitHub Release。下载后所有系统框架符号可直接绑定真实实现。")
                            .font(.footnote)
                            .foregroundStyle(.secondary)
                    }
                    .padding(.vertical, 6)
                }

                Section("导出符号索引（48 MiB）") {
                    if dsc.downloading {
                        ProgressView(value: dsc.total > 0 ? Double(dsc.received) / Double(dsc.total) : 0)
                        HStack {
                            Text("\(dsc.received / 1024 / 1024) / \(dsc.total / 1024 / 1024) MiB")
                            Spacer()
                            Text(dsc.speedText)
                        }
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                        Button("取消") { dsc.cancel() }
                            .buttonStyle(.bordered)
                            .controlSize(.small)
                    } else if !dsc.ready {
                        Button {
                            dsc.download()
                        } label: {
                            Label("从 GitHub 下载", systemImage: "arrow.down.circle.fill")
                                .frame(maxWidth: .infinity, minHeight: 44)
                        }
                        .buttonStyle(.borderedProminent)
                    } else {
                        Label("已就绪", systemImage: "checkmark.circle.fill")
                            .foregroundStyle(Theme.ok)
                            .font(.subheadline)
                    }
                    if let err = dsc.errorText {
                        Label(err, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(Theme.danger)
                    }
                }

                Section("DSC 子缓存（4.9 GiB）") {
                    if sub.downloading {
                        ProgressView(value: sub.fileProgress)
                        HStack {
                            Text(sub.progressText)
                            Spacer()
                            Text(sub.speedText)
                        }
                        .font(.caption.monospacedDigit())
                        .foregroundStyle(.secondary)
                        Text(sub.currentName)
                            .font(.caption2.monospaced())
                            .lineLimit(1)
                        Button("取消下载（保留断点）") { sub.cancel() }
                            .buttonStyle(.bordered)
                            .controlSize(.small)
                    } else if !sub.ready {
                        Button {
                            sub.start()
                        } label: {
                            Label("从 GitHub 下载完整子缓存", systemImage: "arrow.down.circle.fill")
                                .frame(maxWidth: .infinity, minHeight: 44)
                        }
                        .buttonStyle(.borderedProminent)
                    } else {
                        Label("78 个子缓存已就绪", systemImage: "checkmark.circle.fill")
                            .foregroundStyle(Theme.ok)
                            .font(.subheadline)
                    }
                    if let err = sub.errorText {
                        Label(err, systemImage: "exclamationmark.triangle.fill")
                            .font(.footnote)
                            .foregroundStyle(Theme.danger)
                    }
                }
            }
            .navigationTitle("获取系统框架")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button((dsc.ready && sub.ready) ? "完成" : "稍后") { dismiss() }
                }
            }
        }
        .onAppear {
            Task { await sub.loadManifest() }
        }
    }
}
