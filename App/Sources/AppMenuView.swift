import SwiftUI

/// "App" menu — the only place where IPA import happens.
struct AppMenuView: View {
    @ObservedObject var data = GuestData.shared
    @ObservedObject var engine = RyContainerEngine.shared
    @State private var statusMessage: String?
    @State private var statusIsError = false
    @State private var selectedAppID: String?

    var body: some View {
        List {
            if let msg = statusMessage {
                HStack(spacing: 8) {
                    Image(systemName: statusIsError ? "exclamationmark.triangle.fill" : "checkmark.circle.fill")
                    Text(msg).font(.system(size: 12))
                    Spacer()
                }
                .foregroundColor(statusIsError ? Theme.danger : Theme.ok)
                .padding(.vertical, 4)
            }
            if !engine.lastAppDiag.isEmpty {
                Text(engine.lastAppDiag)
                    .font(.system(size: 10, design: .monospaced))
                    .foregroundColor(Theme.textMuted)
                    .padding(.vertical, 2)
            }

            Section {
                HStack(spacing: 8) {
                    CapabilityChip(name: "Net", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_NETWORK) != 0)
                    CapabilityChip(name: "Cam", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_CAMERA) != 0)
                    CapabilityChip(name: "Audio", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_AUDIO_OUT) != 0)
                    CapabilityChip(name: "Video", on: RyHostBridge.shared.capabilities & UInt32(RY_CAP_VIDEO_OUT) != 0)
                    Spacer()
                }
            } header: {
                Text("宿主桥接能力")
            }

            Section {
                if data.apps.isEmpty {
                    VStack(spacing: 10) {
                        Image(systemName: "app.badge.plus")
                            .font(.system(size: 32))
                            .foregroundColor(Theme.textFaint)
                        Text("还没有导入 IPA")
                            .font(.system(size: 14, weight: .medium))
                        Text("点右上角 + 选择 .ipa 文件，数据保存在 GuestData/App")
                            .font(.system(size: 11))
                            .foregroundColor(Theme.textMuted)
                            .multilineTextAlignment(.center)
                    }
                    .frame(maxWidth: .infinity)
                    .padding(.vertical, 36)
                } else {
                    ForEach(data.apps) { app in
                        HStack(spacing: 12) {
                            RoundedRectangle(cornerRadius: 10)
                                .fill(Theme.accentDim)
                                .frame(width: 42, height: 42)
                                .overlay(
                                    Image(systemName: "app.fill")
                                        .font(.system(size: 20))
                                        .foregroundColor(Theme.accent)
                                )
                            VStack(alignment: .leading, spacing: 2) {
                                Text(app.name)
                                    .font(.system(size: 14, weight: .medium))
                                Text(app.id)
                                    .font(.system(size: 10, design: .monospaced))
                                    .foregroundColor(Theme.textMuted)
                                    .lineLimit(1)
                                Text("\(formatBytes(app.size)) · Documents / Library")
                                    .font(.system(size: 10))
                                    .foregroundColor(Theme.textFaint)
                            }
                            Spacer()
                            Button {
                                launch(app)
                            } label: {
                                Text(selectedAppID == app.id && engine.showScreen ? "运行中" : "启动")
                                    .font(.system(size: 12, weight: .medium))
                                    .padding(.horizontal, 12)
                                    .padding(.vertical, 6)
                                    .background(Theme.accentDim, in: Capsule())
                            }
                            .buttonStyle(.plain)
                        }
                        .padding(.vertical, 4)
                        .swipeActions(edge: .trailing, allowsFullSwipe: false) {
                            Button(role: .destructive) {
                                data.removeApp(app)
                                if selectedAppID == app.id { selectedAppID = nil }
                            } label: {
                                Label("删除", systemImage: "trash")
                            }
                        }
                    }
                }
            } header: {
                Text("已安装 (\(data.apps.count))")
            }
        }
        .navigationTitle("App")
        .toolbar {
            ToolbarItem(placement: .topBarTrailing) {
                Button {
                    DocPicker.present(asCopy: false) { result in
                        switch result {
                        case .success(let url):
                            switch data.importIPA(from: url) {
                            case .success(let app):
                                statusIsError = false
                                statusMessage = "已导入 \(app.name) (\(app.id))"
                            case .failure(let err):
                                statusIsError = true
                                statusMessage = "导入失败：\(err.localizedDescription)"
                            }
                        case .failure(let err):
                            statusIsError = true
                            statusMessage = "选取失败：\(err.localizedDescription)"
                        }
                    }
                } label: {
                    Image(systemName: "plus")
                        .font(.system(size: 16, weight: .semibold))
                }
            }
        }
    }

    private func launch(_ app: InstalledApp) {
        selectedAppID = app.id
        RyLog.log("host", "launch \(app.id) from \(app.ipaName)")
        if KernelAssetManager.shared.requestIfNeeded() {
            statusIsError = true
            statusMessage = "内核未就绪，请先下载或提取 bootkc"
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
            .font(.system(size: 10, weight: .medium))
            .padding(.horizontal, 8)
            .padding(.vertical, 3)
            .background((on ? Theme.ok : Theme.textFaint).opacity(0.14), in: Capsule())
            .foregroundColor(on ? Theme.ok : Theme.textMuted)
    }
}
