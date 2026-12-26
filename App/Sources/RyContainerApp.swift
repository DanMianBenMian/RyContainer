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

            // v16: no host top bar or floating capsule over the guest desktop.
            // Diagnostics stay in RyLog / LAN dev server; the guest SpringBoard
            // owns the entire screen (including its own status bar and Home key).
        }
        .overlay {
            if engine.running && !engine.desktopActive {
                BootScreenView(engine: engine)
            } else if engine.desktopActive {
                GuestScreenView(showTestBadge: false, acceptsInput: true)
                    .statusBarHidden(true)
                    .persistentSystemOverlays(.hidden)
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
