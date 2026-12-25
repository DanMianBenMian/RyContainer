import SwiftUI

@main
struct RyContainerApp: App {
    init() {
        RyLog.start()
        GuestData.shared.mount()
        _ = RyBridgeController.shared
    }

    var body: some Scene {
        WindowGroup {
            RootView()
                .preferredColorScheme(.light)
        }
    }
}

/// The native UI drawn on top of the guest kernel screen.
///
/// Strictly two menus: App and File. Both are native host-surface SwiftUI,
/// never running inside the microkernel. When the kernel is up, the guest
/// framebuffer sits behind the translucent shell so the display path is real.
struct RootView: View {
    @ObservedObject private var engine = RyContainerEngine.shared
    @State private var selection: Tab = .app
    @State private var showConsole = false

    enum Tab: Hashable { case app, file }

    var body: some View {
        ZStack {
            if engine.showScreen {
                GuestScreenView().ignoresSafeArea()
            } else {
                Theme.canvas.ignoresSafeArea()
            }

            VStack(spacing: 0) {
                topBar
                TabView(selection: $selection) {
                    AppMenuView(engine: engine)
                        .tabItem {
                            Label("App", systemImage: "app.badge")
                        }
                        .tag(Tab.app)
                    FileMenuView()
                        .tabItem {
                            Label("File", systemImage: "folder")
                        }
                        .tag(Tab.file)
                }
                .tabViewStyle(.page(indexDisplayMode: .never))
            }
            .background(engine.showScreen ? AnyShapeStyle(.ultraThinMaterial)
                                          : AnyShapeStyle(Theme.canvas))
        }
        .sheet(isPresented: $showConsole) { ConsoleSheet() }
    }

    private var topBar: some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text("RyContainer")
                    .font(.system(size: 17, weight: .semibold))
                Text(engine.running ? "内核执行中…" :
                     engine.showScreen ? "内核 \(engine.lastStatus) · rc=\(engine.lastRC)" : "内核待机")
                    .font(.system(size: 11))
                    .foregroundColor(Theme.textMuted)
            }
            Spacer()
            Button {
                if engine.running { engine.stop() }
                else { engine.start() }
            } label: {
                Label(engine.running ? "停止" : "启动内核",
                      systemImage: engine.running ? "stop.circle" : "play.circle.fill")
                    .font(.system(size: 13, weight: .medium))
                    .padding(.horizontal, 12)
                    .padding(.vertical, 7)
                    .background(Theme.accentDim, in: Capsule())
            }
            Button {
                showConsole = true
            } label: {
                Image(systemName: "terminal")
                    .font(.system(size: 15))
                    .foregroundColor(Theme.textMuted)
                    .frame(width: 32, height: 32)
                    .background(Theme.surfaceHi, in: Circle())
            }
        }
        .padding(.horizontal, 18)
        .padding(.vertical, 10)
        .background(.ultraThinMaterial)
    }
}

private struct ConsoleSheet: View {
    @State private var lines: [RyLog.Entry] = RyLog.recent(600)
    private let timer = Timer.publish(every: 1.0, on: .main, in: .common).autoconnect()

    var body: some View {
        NavigationStack {
            ScrollView {
                LazyVStack(alignment: .leading, spacing: 2) {
                    ForEach(lines) { e in
                        Text("[\(e.time)] \(e.level.uppercased()) \(e.tag): \(e.message)")
                            .font(.system(size: 10, design: .monospaced))
                            .foregroundColor(e.level == "error" ? Theme.danger : Theme.text)
                            .frame(maxWidth: .infinity, alignment: .leading)
                    }
                }
                .padding(12)
            }
            .background(Theme.canvas)
            .navigationTitle("底层原始日志")
            .toolbar {
                ToolbarItem(placement: .topBarTrailing) {
                    Button("关闭") { lines = RyLog.recent(600) }
                }
            }
        }
        .onReceive(timer) { _ in lines = RyLog.recent(600) }
    }
}
