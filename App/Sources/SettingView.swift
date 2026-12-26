import SwiftUI

/// Native "Setting" tab — LAN developer console and runtime engine parameters.
struct SettingView: View {
    @ObservedObject private var server = DevServer.shared
    @ObservedObject private var kernel = KernelAssetManager.shared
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
        .onAppear { bootGateText = String(ry_engine_get_boot_gate()) }
    }
}
