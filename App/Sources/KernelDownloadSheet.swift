import SwiftUI

/// First-launch prompt for the externally hosted kernelcache.
struct KernelDownloadSheet: View {
    @ObservedObject var kernel = KernelAssetManager.shared
    @Environment(\.dismiss) private var dismiss

    var body: some View {
        VStack(spacing: 18) {
            Image(systemName: "cpu")
                .font(.system(size: 44))
                .foregroundColor(Theme.accent)
                .padding(.top, 12)

            Text("需要拉取 iPadOS 27b2 内核")
                .font(.system(size: 20, weight: .semibold))

            Text("为了保持安装包体积，bootkc（约 66 MiB）托管在 GitHub Release。首次启动需下载到 App 沙箱；下载后离线可用，也可从 IPSW 提取。")
                .font(.system(size: 13))
                .foregroundColor(Theme.textMuted)
                .multilineTextAlignment(.center)
                .padding(.horizontal, 12)

            if kernel.downloading {
                VStack(alignment: .leading, spacing: 8) {
                    ProgressView(value: kernel.total > 0 ? Double(kernel.received) / Double(kernel.total) : 0)
                        .progressViewStyle(.linear)
                    HStack {
                        Text("\(formatBytes(kernel.received)) / \(formatBytes(kernel.total))")
                        Spacer()
                        Text(kernel.speedText)
                    }
                    .font(.system(size: 11, design: .monospaced))
                    .foregroundColor(Theme.textMuted)
                }
                .padding(.horizontal, 20)
            }

            if let err = kernel.errorText {
                Text(err)
                    .font(.system(size: 12))
                    .foregroundColor(Theme.danger)
                    .multilineTextAlignment(.center)
                    .padding(.horizontal, 16)
            }

            VStack(spacing: 10) {
                Button {
                    kernel.download()
                } label: {
                    Label(kernel.downloading ? "正在下载…" : "从 GitHub 下载内核",
                          systemImage: "arrow.down.circle.fill")
                        .font(.system(size: 14, weight: .medium))
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 11)
                        .background(Theme.accentDim, in: RoundedRectangle(cornerRadius: 12))
                }
                .disabled(kernel.downloading)

                Button {
                    DocPicker.present(asCopy: false) { result in
                        if case .success(let url) = result {
                            kernel.installFromIPSW(from: url)
                        }
                    }
                } label: {
                    Label("从 IPSW 提取内核", systemImage: "doc.zipper")
                        .font(.system(size: 13))
                        .foregroundColor(Theme.text)
                        .frame(maxWidth: .infinity)
                        .padding(.vertical, 10)
                        .background(Theme.surfaceHi, in: RoundedRectangle(cornerRadius: 12))
                }
                .disabled(kernel.downloading)

                if kernel.ready {
                    Button("完成") { dismiss() }
                        .font(.system(size: 13, weight: .medium))
                }
            }
            .padding(.horizontal, 24)
            Spacer()
        }
        .background(Theme.canvas)
    }

    private func formatBytes(_ n: Int64) -> String {
        if n <= 0 { return "0 B" }
        if n < 1024 * 1024 { return String(format: "%.1f KiB", Double(n) / 1024) }
        return String(format: "%.1f MiB", Double(n) / 1024 / 1024)
    }
}
