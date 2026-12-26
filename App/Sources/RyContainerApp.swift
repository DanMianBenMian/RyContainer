import SwiftUI

@main
struct RyContainerApp: App {
    init() {
        RyLog.start()
        GuestData.shared.mount()
        _ = RyBridgeController.shared
        _ = KernelAssetManager.shared.check()
    }

    var body: some Scene {
        WindowGroup {
            RootView()
        }
    }
}

/// Native two-tab shell: App and File. Both tabs are ordinary host SwiftUI
/// with their own NavigationStack, never guest processes. A compact floating
/// capsule reports live kernel execution without blocking navigation.
struct RootView: View {
    @ObservedObject private var engine = RyContainerEngine.shared
    @ObservedObject private var kernel = KernelAssetManager.shared
    @ObservedObject private var dsc = DscAssetManager.shared
    @State private var selection: Tab = .app
    @State private var showConsole = false

    enum Tab: Hashable { case app, file, setting }

    var body: some View {
        ZStack(alignment: .bottom) {
            TabView(selection: $selection) {
                AppMenuView(engine: engine)
                    .tabItem { Label("App", systemImage: "app.badge") }
                    .tag(Tab.app)
                FileMenuView()
                    .tabItem { Label("File", systemImage: "folder") }
                    .tag(Tab.file)
                SettingView()
                    .tabItem { Label("Setting", systemImage: "gearshape") }
                    .tag(Tab.setting)
            }

            if engine.running && engine.desktopActive {
                liveCapsule
                    .padding(.bottom, 76)   // clear of the native tab bar and home indicator
                    .transition(.move(edge: .bottom).combined(with: .opacity))
                    .animation(.easeOut(duration: 0.2), value: engine.running)
            }
        }
        .overlay {
            if engine.running && !engine.desktopActive {
                BootScreenView(engine: engine)
            } else if engine.desktopActive {
                DesktopView()
                    .transition(.opacity)
            }
        }
        .animation(.easeOut(duration: 0.35), value: engine.desktopActive)
        .animation(.easeOut(duration: 0.25), value: engine.running)
        .sheet(isPresented: $showConsole) { ConsoleSheet() }
        .sheet(isPresented: $kernel.showPrompt) { KernelDownloadSheet() }
        .sheet(isPresented: $dsc.showPrompt) { DscDownloadSheet() }
        .environmentObject(kernel)
        .environment(\.openConsole, OpenConsoleAction { showConsole = true })
        .onAppear {
            _ = DscAssetManager.shared.requestIfNeeded()
            Task { await DscSubcacheManager.shared.loadManifest() }
        }
    }

    private var liveCapsule: some View {
        HStack(spacing: 10) {
            ProgressView()
                .progressViewStyle(.circular)
                .controlSize(.small)
            VStack(alignment: .leading, spacing: 1) {
                Text(engine.stageText)
                    .font(.caption.weight(.semibold))
                    .lineLimit(1)
                Text("\(engine.executedInsns.formatted()) 条 · \(String(format: "%.1f", engine.mips)) MIPS · PC=0x\(String(engine.currentPC, radix: 16))")
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.secondary)
                    .lineLimit(1)
            }
            Spacer(minLength: 0)
            Button(role: .destructive) { engine.stop() } label: {
                Text("停止")
                    .font(.subheadline.weight(.medium))
            }
            .buttonStyle(.bordered)
            .controlSize(.small)
        }
        .padding(.horizontal, 14)
        .padding(.vertical, 9)
        .background(.regularMaterial, in: Capsule())
        .shadow(color: .black.opacity(0.12), radius: 8, y: 3)
        .padding(.horizontal, 16)
    }
}

struct OpenConsoleAction {
    let run: () -> Void
}

extension EnvironmentValues {
    var openConsole: OpenConsoleAction {
        get { self[OpenConsoleKey.self] }
        set { self[OpenConsoleKey.self] = newValue }
    }
}

struct OpenConsoleKey: EnvironmentKey {
    static let defaultValue = OpenConsoleAction {}
}

private struct ConsoleSheet: View {
    @Environment(\.dismiss) private var dismiss
    @State private var lines: [RyLog.Entry] = RyLog.recent(600)
    private let timer = Timer.publish(every: 1.0, on: .main, in: .common).autoconnect()

    var body: some View {
        NavigationStack {
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 2) {
                    ForEach(lines) { e in
                        Text("[\(e.time)] \(e.level.uppercased()) \(e.tag): \(e.message)")
                            .font(.system(size: 10, design: .monospaced))
                            .foregroundStyle(e.level == "error" ? Theme.danger : Theme.text)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }
                }
                .padding(12)
            }
            .background(Theme.canvas)
            .navigationTitle("底层原始日志")
            .navigationBarTitleDisplayMode(.inline)
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("刷新") { lines = RyLog.recent(600) }
                }
                ToolbarItem(placement: .topBarLeading) {
                    Button("关闭") { dismiss() }
                }
            }
        }
        .onReceive(timer) { _ in lines = RyLog.recent(600) }
    }
}
