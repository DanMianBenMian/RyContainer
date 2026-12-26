import SwiftUI

/// Native "Setting" tab — LAN developer console and runtime engine parameters.
struct SettingView: View {
    @ObservedObject private var server = DevServer.shared
    @ObservedObject private var kernel = KernelAssetManager.shared
    @ObservedObject private var dsc = DscAssetManager.shared
    @ObservedObject private var sub = DscSubcacheManager.shared
    @Environment(\.openConsole) private var openConsole
    @State private var bootGateText = "50000000"
    @State private var copied = false

    var body: some View {
        NavigationStack {
            List {
                Section("局域网开发者调试") {
                    Toggle(isOn: Binding(
                        get: { server.enabled },
                        set: { DevServer.shared.setEnabled($0) }
                    )) {
                        Label("允许局域网调试", systemImage: "server.rack")
                    }
                    .toggleStyle(.switch)

                    if server.enabled {
                        HStack(spacing: 10) {
                            VStack(alignment: .leading, spacing: 2) {
                                Text("访问地址")
                                    .font(.caption)
                                    .foregroundStyle(.secondary)
                                Text(server.addressText)
                                    .font(.footnote.monospaced())
                                    .textSelection(.enabled)
                            }
                            Spacer(minLength: 0)
                            Button {
                                UIPasteboard.general.string = server.addressText
                                copied = true
                                DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) { copied = false }
                            } label: {
                                Label(copied ? "已复制" : "复制", systemImage: copied ? "checkmark" : "doc.on.doc")
                            }
                            .buttonStyle(.bordered)
                            .controlSize(.small)
                        }
                        .padding(.vertical, 2)

                        HStack {
                            Text("已处理 \(server.requestCount) 次请求")
                                .font(.caption2.monospacedDigit())
                                .foregroundStyle(.tertiary)
                            Spacer(minLength: 0)
                            Text("TCP 8089")
                                .font(.caption2.monospaced())
                                .foregroundStyle(.tertiary)
                        }
                    }

                    if !server.lastError.isEmpty {
                        Text(server.lastError)
                            .font(.caption)
                            .foregroundStyle(Theme.danger)
                    }

                    Text("开启后 iPad 在端口 8089 监听，同一 Wi-Fi 下的电脑可打开上面的地址：启动/停止内核、查底层日志、调引擎参数、编辑源码工作区。仅限受信任的局域网，无鉴权，不用时请关闭。")
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                }

                Section("引擎运行时参数") {
                    HStack(spacing: 10) {
                        VStack(alignment: .leading, spacing: 2) {
                            Text("桌面进入门槛（指令条数）")
                                .font(.subheadline.weight(.medium))
                            Text("临时代理条件，等待真实 XNU boot 标记替换")
                                .font(.caption2)
                                .foregroundStyle(.secondary)
                        }
                        Spacer(minLength: 0)
                        TextField("50000000", text: $bootGateText)
                            .keyboardType(.numberPad)
                            .multilineTextAlignment(.trailing)
                            .frame(width: 110)
                            .textFieldStyle(.roundedBorder)
                    }
                    Button("应用门槛") {
                        let v = UInt64(bootGateText) ?? 50_000_000
                        ry_engine_set_boot_gate(v)
                        RyLog.log("setting", "boot gate set to \(v)")
                    }
                    .buttonStyle(.bordered)
                    .controlSize(.small)
                }

                Section("系统框架与符号（DSC）") {
                    HStack {
                        Text("DSC 子缓存")
                        Spacer()
                        Text("\(dsc.subcacheCount) 个文件")
                            .font(.caption.monospaced())
                            .foregroundStyle(dsc.subcacheCount >= 70 ? Theme.ok : .secondary)
                    }
                    HStack {
                        Text("导出符号索引")
                        Spacer()
                        Text(dsc.ready ? "已就绪（453 万）" : "未下载")
                            .font(.caption)
                            .foregroundStyle(dsc.ready ? Theme.ok : Theme.danger)
                    }
                    if dsc.downloading {
                        VStack(alignment: .leading, spacing: 4) {
                            ProgressView(value: Double(dsc.received),
                                         total: Double(max(1, dsc.total)))
                            HStack {
                                Text("\(dsc.received / 1024 / 1024) / \(dsc.total / 1024 / 1024) MiB")
                                    .font(.caption2.monospacedDigit())
                                Spacer()
                                Text(dsc.speedText)
                                    .font(.caption2.monospacedDigit())
                            }
                            .foregroundStyle(.secondary)
                        }
                        Button("取消下载") { dsc.cancel() }
                            .buttonStyle(.bordered)
                            .controlSize(.small)
                    } else if !dsc.ready {
                        Button {
                            dsc.download()
                        } label: {
                            Label("从 GitHub 下载符号索引（48 MiB）", systemImage: "arrow.down.circle")
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.small)
                    }
                    if let err = dsc.errorText {
                        Text(err).font(.caption).foregroundStyle(Theme.danger)
                    }

                    Divider()

                    HStack {
                        Text("DSC 子缓存（5.2 GB）")
                        Spacer()
                        Text(sub.ready ? "已就绪（78 个）" : "\(sub.completedCount)/\(sub.totalCount > 0 ? sub.totalCount  : 78) 个")
                            .font(.caption.monospaced())
                            .foregroundStyle(sub.ready ? Theme.ok : .secondary)
                    }
                    if sub.downloading {
                        VStack(alignment: .leading, spacing: 4) {
                            ProgressView(value: sub.fileProgress)
                            HStack {
                                Text(sub.progressText)
                                Spacer()
                                Text(sub.speedText)
                            }
                            .font(.caption2.monospacedDigit())
                            Text(sub.currentName)
                                .font(.caption2.monospaced())
                                .lineLimit(1)
                                .foregroundStyle(.secondary)
                        }
                        Button("取消下载（保留断点）") { sub.cancel() }
                            .buttonStyle(.bordered)
                            .controlSize(.small)
                    } else if !sub.ready {
                        Button {
                            sub.start()
                        } label: {
                            Label("从 GitHub 下载完整子缓存（4.9 GiB）", systemImage: "arrow.down.circle")
                        }
                        .buttonStyle(.bordered)
                        .controlSize(.small)
                    }
                    if let err = sub.errorText {
                        Text(err).font(.caption).foregroundStyle(Theme.danger)
                    }
                    Text("大文件不打包进 IPA：内核、453 万导出符号索引与 78 个 DSC 子缓存均托管在 GitHub Release，下载到「文件 → 我的 iPad → RyContainer → DSC」，逐文件校验 SHA-256 后自动挂载。")
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                }

                Section("状态") {
                    HStack {
                        Text("内核文件")
                        Spacer()
                        Text(kernel.ready ? "已就绪（bootkc）" : "未就绪")
                            .font(.caption)
                            .foregroundStyle(kernel.ready ? Theme.ok : Theme.danger)
                    }
                    HStack {
                        Text("宿主桥接能力")
                        Spacer()
                        Text(String(format: "0x%02x", RyHostBridge.shared.capabilities))
                            .font(.caption.monospaced())
                            .foregroundStyle(.secondary)
                    }
                    Button {
                        openConsole.run()
                    } label: {
                        Label("查看底层原始日志", systemImage: "terminal")
                    }
                }
            }
            .navigationTitle("Setting")
        }
        .onAppear {
            bootGateText = String(ry_engine_get_boot_gate())
            kernel.check()
            dsc.check()
            dsc.refreshSubcacheCount()
            sub.refreshStatus()
            Task { await sub.loadManifest() }
        }
    }
}
