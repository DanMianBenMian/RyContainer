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
    @ObservedObject private var kernel = KernelAssetManager.shared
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

            if engine.running {
                executionOverlay
            }
        }
        .sheet(isPresented: $showConsole) { ConsoleSheet() }
        .sheet(isPresented: $kernel.showPrompt) { KernelDownloadSheet() }
        .onAppear { _ = kernel.requestIfNeeded() }
    }

    private var topBar: some View {
        HStack(spacing: 12) {
            VStack(alignment: .leading, spacing: 2) {
                Text("RyContainer")
                    .font(.system(size: 17, weight: .semibold))
                Text(engine.running ? engine.stageText :
                     engine.showScreen ? "内核 \(engine.lastStatus) · rc=\(engine.lastRC)" : "内核待机")
                    .font(.system(size: 11))
                    .foregroundColor(Theme.textMuted)
                Text("已执行 \(engine.executedInsns) 条\(engine.maxInsns > 0 ? " / \(engine.maxInsns)" : "") · PC=0x\(String(engine.currentPC, radix: 16)) · \(String(format: "%.1f", engine.mips)) MIPS")
                    .font(.system(size: 10, design: .monospaced))
                    .foregroundColor(Theme.textFaint)
                    .lineLimit(1)
            }
            Spacer()
            Button {
                if engine.running {
                    engine.stop()
                } else if !KernelAssetManager.shared.requestIfNeeded() {
                    engine.start()
                }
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

    private var executionOverlay: some View {
        VStack(spacing: 14) {
            ProgressView()
                .progressViewStyle(.circular)
            Text(engine.stageText)
                .font(.system(size: 15, weight: .semibold))
            VStack(spacing: 4) {
                Text("已执行 \(engine.executedInsns) 条指令")
                    .font(.system(size: 22, weight: .semibold, design: .monospaced))
                if engine.maxInsns > 0 {
                    ProgressView(value: Double(min(engine.executedInsns, engine.maxInsns)),
                                 total: Double(engine.maxInsns))
                        .progressViewStyle(.linear)
                        .frame(width: 260)
                    Text("上限 \(engine.maxInsns) 条 · \(String(format: "%.1f", engine.mips)) MIPS")
                        .font(.system(size: 11, design: .monospaced))
                        .foregroundColor(Theme.textMuted)
                }
                Text("PC=0x\(String(engine.currentPC, radix: 16)) · \(engine.liveStage == 2 ? "EL0 App" : "EL1 Kernel")")
                    .font(.system(size: 11, design: .monospaced))
                    .foregroundColor(Theme.textFaint)
            }
            Button("停止") { engine.stop() }
                .font(.system(size: 13, weight: .medium))
                .padding(.horizontal, 20)
                .padding(.vertical, 7)
                .background(Theme.surfaceHi, in: Capsule())
        }
        .padding(28)
        .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 20))
        .shadow(radius: 16)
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
