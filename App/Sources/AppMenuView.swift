import SwiftUI

/// Native "App" tab — the only place where IPA import happens.
struct AppMenuView: View {
    @ObservedObject var data = GuestData.shared
    @ObservedObject var engine: RyContainerEngine
    @EnvironmentObject private var kernel: KernelAssetManager
    @Environment(\.openConsole) private var openConsole
    @State private var statusMessage: String?
    @State private var statusIsError = false

    var body: some View {
        NavigationStack {
            List {
                if let msg = statusMessage {
                    Section {
                        Label(msg, systemImage: statusIsError ? "exclamationmark.triangle.fill" : "checkmark.circle.fill")
                            .font(.footnote)
                            .foregroundStyle(statusIsError ? Theme.danger : Theme.ok)
                    }
                }

                kernelSection
                engineSection
                appsSection
                capabilitiesSection
            }
            .navigationTitle("App")
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button {
                        DocPicker.present(asCopy: false, allowsMultipleSelection: true) { result in
                            switch result {
                            case .success(let urls):
                                var ok = 0
                                var firstErr: String?
                                for url in urls {
                                    guard url.pathExtension.lowercased() == "ipa" else {
                                        if firstErr == nil {
                                            firstErr = "\(url.lastPathComponent)：不是 .ipa 文件"
                                        }
                                        continue
                                    }
                                    switch data.importIPA(from: url) {
                                    case .success:
                                        ok += 1
                                    case .failure(let err):
                                        if firstErr == nil {
                                            firstErr = "\(url.lastPathComponent)：\(err.localizedDescription)"
                                        }
                                    }
                                }
                                statusIsError = (ok == 0)
                                if let firstErr {
                                    statusMessage = ok > 0
                                        ? "已导入 \(ok) 个，\(urls.count - ok) 个失败：\(firstErr)"
                                        : "导入失败：\(firstErr)"
                                } else {
                                    statusMessage = "已导入 \(ok) 个 IPA"
                                }
                            case .failure(let err):
                                statusIsError = true
                                statusMessage = "选取失败：\(err.localizedDescription)"
                            }
                        }
                    } label: {
                        Image(systemName: "plus")
                            .font(.system(size: 17, weight: .semibold))
                            .frame(minWidth: 44, minHeight: 44)
                    }
                    .accessibilityLabel("导入 IPA")
                }
            }
        }
    }

    @ViewBuilder
    private var kernelSection: some View {
        if !kernel.ready {
            Section("内核") {
                HStack(spacing: 12) {
                    Image(systemName: "cpu.fill")
                        .font(.title2)
                        .foregroundStyle(.orange)
                        .frame(width: 34)
                    VStack(alignment: .leading, spacing: 2) {
                        Text(kernel.downloading ? "正在获取内核…" : "内核未就绪")
                            .font(.subheadline.weight(.medium))
                        Text("bootkc 约 66 MiB，首次使用从 GitHub 下载")
                            .font(.caption)
                            .foregroundStyle(.secondary)
                    }
                    Spacer(minLength: 0)
                    if !kernel.downloading {
                        Button("获取") { kernel.showPrompt = true }
                            .buttonStyle(.bordered)
                    }
                }
                .padding(.vertical, 4)

                if kernel.downloading {
                    VStack(alignment: .leading, spacing: 6) {
                        ProgressView(value: kernel.total > 0 ? Double(kernel.received) / Double(kernel.total) : 0)
                        HStack {
                            Text("\(formatBytes(kernel.received)) / \(formatBytes(kernel.total))")
                            Spacer()
                            Text(kernel.speedText)
                        }
                        .font(.caption2.monospacedDigit())
                        .foregroundStyle(.secondary)
                    }
                    .padding(.vertical, 4)
                }
                if let err = kernel.errorText {
                    Text(err)
                        .font(.caption)
                        .foregroundStyle(Theme.danger)
                }
            }
        }
    }

    @ViewBuilder
    private var engineSection: some View {
        Section("引擎") {
            if engine.running {
                HStack(spacing: 12) {
                    ProgressView()
                        .progressViewStyle(.circular)
                        .controlSize(.small)
                    VStack(alignment: .leading, spacing: 3) {
                        Text(engine.stageText)
                            .font(.subheadline.weight(.medium))
                        Text("\(engine.executedInsns.formatted()) 条 · \(String(format: "%.1f", engine.mips)) MIPS")
                            .font(.caption.monospacedDigit())
                            .foregroundStyle(.secondary)
                        Text("PC=0x\(String(engine.currentPC, radix: 16)) · \(engine.liveStage == 2 ? "EL0 App" : "EL1 Kernel") · 无指令上限")
                            .font(.caption2.monospacedDigit())
                            .foregroundStyle(.tertiary)
                    }
                }
                .padding(.vertical, 4)
            } else {
                Button {
                    if kernel.requestIfNeeded() {
                        statusIsError = true
                        statusMessage = "请先获取内核（下载或 IPSW 提取）"
                    } else {
                        engine.start()
                    }
                } label: {
                    Label("启动内核", systemImage: "play.circle.fill")
                        .frame(maxWidth: .infinity, minHeight: 44)
                }
                .buttonStyle(.borderedProminent)
            }

            if engine.showScreen && !engine.running {
                HStack {
                    VStack(alignment: .leading, spacing: 2) {
                        Text(engine.lastStatus)
                            .font(.caption.weight(.medium))
                            .lineLimit(2)
                        Text("累计 \(engine.executedInsns.formatted()) 条 · rc=\(engine.lastRC)")
                            .font(.caption2.monospacedDigit())
                            .foregroundStyle(.secondary)
                    }
                    Spacer(minLength: 0)
                    Button { openConsole.run() } label: {
                        Label("日志", systemImage: "terminal")
                    }
                    .buttonStyle(.bordered)
                }
                .padding(.vertical, 2)
            }

            if !engine.lastAppDiag.isEmpty {
                Text(engine.lastAppDiag)
                    .font(.caption2.monospaced())
                    .foregroundStyle(.secondary)
                    .textSelection(.enabled)
            }
        }
    }

    private var appsSection: some View {
        Section("已安装 (\(data.apps.count))") {
            if data.apps.isEmpty {
                ContentUnavailableView {
                    Label("还没有导入 IPA", systemImage: "app.badge.plus")
                } description: {
                    Text("点右上角 + 选择 .ipa 文件；数据保存在 GuestData/App")
                }
                .padding(.vertical, 16)
            } else {
                ForEach(data.apps) { app in
                    HStack(spacing: 12) {
                        RoundedRectangle(cornerRadius: 11, style: .continuous)
                            .fill(Theme.accentDim)
                            .frame(width: 44, height: 44)
                            .overlay(
                                Image(systemName: "app.fill")
                                    .font(.system(size: 21))
                                    .foregroundStyle(Theme.accent)
                            )
                        VStack(alignment: .leading, spacing: 2) {
                            Text(app.name)
                                .font(.subheadline.weight(.medium))
                                .lineLimit(1)
                            Text(app.id)
                                .font(.caption2.monospaced())
                                .foregroundStyle(.secondary)
                                .lineLimit(1)
                            Text("\(formatBytes(app.size)) · Documents / Library")
                                .font(.caption2)
                                .foregroundStyle(.tertiary)
                        }
                        Spacer(minLength: 0)
                        Button { launch(app) } label: {
                            Text("启动")
                                .frame(minHeight: 44)
                        }
                        .buttonStyle(.bordered)
                        .disabled(engine.running)
                    }
                    .padding(.vertical, 2)
                    .swipeActions(edge: .trailing, allowsFullSwipe: false) {
                        Button(role: .destructive) {
                            data.removeApp(app)
                        } label: {
                            Label("删除", systemImage: "trash")
                        }
                    }
                }
            }
        }
    }

    private var capabilitiesSection: some View {
        DisclosureGroup("宿主桥接能力") {
            HStack(spacing: 8) {
                CapabilityChip(name: "网络", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_NETWORK) != 0)
                CapabilityChip(name: "相机", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_CAMERA) != 0)
                CapabilityChip(name: "音频", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_AUDIO_OUT) != 0)
                CapabilityChip(name: "视频", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_VIDEO_OUT) != 0)
                Spacer(minLength: 0)
            }
            .padding(.vertical, 4)
        }
    }

    private func launch(_ app: InstalledApp) {
        RyLog.log("host", "launch \(app.id) from \(app.ipaName)")
        if kernel.requestIfNeeded() {
            statusIsError = true
            statusMessage = "内核未就绪，请先获取 bootkc"
            return
        }
        statusIsError = false
        statusMessage = "正在加载并运行 \(app.name)…"
        if !engine.running { engine.startApp(app) }
    }

    private func formatBytes(_ n: Int64) -> String {
        if n < 1024 { return "\(n) B" }
        if n < 1024 * 1024 { return String(format: "%.1f KB", Double(n) / 1024) }
        return String(format: "%.1f MB", Double(n) / 1024 / 1024)
    }
}

private struct CapabilityChip: View {
    let name: String
    let on: Bool
    var body: some View {
        Text(name)
            .font(.caption2.weight(.medium))
            .padding(.horizontal, 9)
            .padding(.vertical, 5)
            .background((on ? Color.green : Color.secondary).opacity(0.14), in: Capsule())
            .foregroundStyle(on ? Color.green : Color.secondary)
    }
}
