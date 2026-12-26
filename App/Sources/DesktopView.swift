import SwiftUI

/// Native desktop drawn by the host (NOT a simulated SpringBoard).
/// Shown when the kernel session is active. Apps are launched as tasks on top
/// of the kernel; the floating Home key on the right edge manages them.
struct DesktopView: View {
    @ObservedObject var engine = RyContainerEngine.shared
    @ObservedObject private var data = GuestData.shared
    @Environment(\.openConsole) private var openConsole
    @State private var homeExpanded = false

    private let holdDuration: Double = 1.2

    var body: some View {
        ZStack(alignment: .trailing) {
            ZStack {
                LinearGradient(
                    colors: [Color(.systemBackground),
                             Color.accentColor.opacity(0.10),
                             Color(.secondarySystemBackground)],
                    startPoint: .topLeading, endPoint: .bottomTrailing
                )
                .ignoresSafeArea()

                VStack(spacing: 0) {
                    statusBar
                    ScrollView {
                        VStack(alignment: .leading, spacing: 20) {
                            if let mid = engine.minimizedTaskID,
                               let app = data.apps.first(where: { $0.id == mid }) {
                                Button {
                                    engine.launchFromDesktop(app)
                                } label: {
                                    HStack(spacing: 8) {
                                        Image(systemName: "arrow.down.app.fill")
                                        Text("已最小化：\(app.name) · 点击恢复")
                                            .font(.caption.weight(.medium))
                                        Spacer(minLength: 0)
                                        Image(systemName: "chevron.right")
                                    }
                                    .padding(.horizontal, 12)
                                    .padding(.vertical, 10)
                                    .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 12))
                                }
                                .buttonStyle(.plain)
                                .accessibilityLabel("恢复 \(app.name)")
                            }

                            LazyVGrid(columns: [GridItem(.adaptive(minimum: 92), spacing: 18)],
                                      spacing: 22) {
                                ForEach(data.apps) { app in
                                    appTile(app)
                                }
                            }
                        }
                        .padding(.horizontal, 24)
                        .padding(.top, 22)
                        .padding(.bottom, 40)
                    }
                }
            }

            FloatingHomeKey(
                expanded: $homeExpanded,
                holdDuration: holdDuration,
                onMinimize: { engine.minimizeTask(); homeExpanded = false },
                onKillTask: { engine.killTask(); homeExpanded = false },
                onStopKernel: { engine.stopKernelSession(); homeExpanded = false }
            )
            .padding(.trailing, homeExpanded ? 14 : 0)
        }
    }

    private var statusBar: some View {
        HStack(spacing: 10) {
            VStack(alignment: .leading, spacing: 2) {
                Text("RyContainer")
                    .font(.headline)
                Text(engine.running ? engine.stageText : "桌面 · 内核会话运行中")
                    .font(.caption)
                    .foregroundStyle(.secondary)
                Text("\(engine.executedInsns.formatted()) 条 · \(String(format: "%.1f", engine.mips)) MIPS · PC=0x\(String(engine.currentPC, radix: 16))")
                    .font(.caption2.monospacedDigit())
                    .foregroundStyle(.tertiary)
                    .lineLimit(1)
            }
            Spacer(minLength: 0)
            if engine.running {
                Button { engine.stop() } label: {
                    Image(systemName: "pause.circle")
                        .font(.system(size: 18))
                        .frame(minWidth: 44, minHeight: 44)
                }
                .accessibilityLabel("暂停执行")
            }
            Button { openConsole.run() } label: {
                Image(systemName: "terminal")
                    .font(.system(size: 17))
                    .frame(minWidth: 44, minHeight: 44)
            }
            .accessibilityLabel("底层日志")
        }
        .padding(.horizontal, 20)
        .padding(.vertical, 10)
        .background(.regularMaterial)
    }

    private func appTile(_ app: InstalledApp) -> some View {
        let isActive = engine.activeTaskID == app.id
        let isMinimized = engine.minimizedTaskID == app.id
        return Button {
            engine.launchFromDesktop(app)
        } label: {
            VStack(spacing: 8) {
                ZStack(alignment: .topTrailing) {
                    RoundedRectangle(cornerRadius: 16, style: .continuous)
                        .fill(LinearGradient(colors: [Color.accentColor.opacity(0.26),
                                                      Color.accentColor.opacity(0.10)],
                                             startPoint: .topLeading, endPoint: .bottomTrailing))
                        .frame(width: 64, height: 64)
                        .overlay(
                            RoundedRectangle(cornerRadius: 16, style: .continuous)
                                .strokeBorder(Color.accentColor.opacity(0.28), lineWidth: 1)
                        )
                        .overlay(
                            Text(String(app.name.prefix(1)).uppercased())
                                .font(.system(size: 26, weight: .semibold))
                                .foregroundStyle(Color.accentColor)
                        )
                    if isActive || isMinimized {
                        Circle()
                            .fill(isActive ? Color.green : Color.orange)
                            .frame(width: 10, height: 10)
                            .padding(4)
                    }
                }
                Text(app.name)
                    .font(.caption)
                    .fontWeight(isActive ? .semibold : .regular)
                    .foregroundStyle(.primary)
                    .lineLimit(2)
                    .multilineTextAlignment(.center)
                    .frame(height: 32)
            }
            .frame(maxWidth: .infinity)
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain)
        .accessibilityLabel("启动 \(app.name)")
    }
}

/// Floating Home key docked to the right edge.
///
/// Normal: a thin vertical bar. Tap once to expand into a circular button.
/// Expanded:
///   - single tap → minimize current task and return to desktop
///   - double tap → kill current task
///   - long press → circular progress ring + X symbol, then stop the kernel
struct FloatingHomeKey: View {
    @Binding var expanded: Bool
    let holdDuration: Double
    let onMinimize: () -> Void
    let onKillTask: () -> Void
    let onStopKernel: () -> Void

    @State private var holdProgress: Double = 0
    @State private var holding = false
    @State private var holdTimer: Timer?
    @State private var didHold = false
    @State private var lastTapAt: Date = .distantPast
    @State private var pendingSingle: DispatchWorkItem?

    var body: some View {
        Group {
            if expanded {
                ZStack {
                    Circle()
                        .fill(.regularMaterial)
                        .shadow(color: .black.opacity(0.14), radius: 10, y: 3)
                    Circle()
                        .strokeBorder(Color.blue.opacity(0.55), lineWidth: 1.5)
                        .blur(radius: 0.4)
                    if holding {
                        Circle()
                            .trim(from: 0, to: holdProgress)
                            .stroke(Color.red, style: StrokeStyle(lineWidth: 4, lineCap: .round))
                            .rotationEffect(.degrees(-90))
                            .padding(3)
                    }
                    Image(systemName: holding ? "xmark" : "house.fill")
                        .font(.system(size: holding ? 22 : 20, weight: .semibold))
                        .foregroundStyle(holding ? Color.red : Color.accentColor)
                        .scaleEffect(holding ? 1.12 : 1.0)
                        .animation(.easeOut(duration: 0.12), value: holding)
                }
                .frame(width: 56, height: 56)
                .simultaneousGesture(
                    DragGesture(minimumDistance: 0)
                        .onChanged { _ in startHold() }
                        .onEnded { _ in
                            endHold()
                            if !didHold { handleTapEnd() }
                        }
                )
            } else {
                Capsule()
                    .fill(.regularMaterial)
                    .frame(width: 5, height: 56)
                    .overlay(
                        Capsule().strokeBorder(Color.blue.opacity(0.45), lineWidth: 0.8)
                    )
                    .shadow(color: .black.opacity(0.10), radius: 4)
                    .onTapGesture {
                        withAnimation(.spring(response: 0.28, dampingFraction: 0.7)) {
                            expanded = true
                        }
                    }
            }
        }
        .onDisappear { holdTimer?.invalidate() }
    }

    private func startHold() {
        guard holdTimer == nil else { return }
        didHold = false
        holding = true
        holdProgress = 0
        let started = Date()
        holdTimer = Timer.scheduledTimer(withTimeInterval: 0.02, repeats: true) { t in
            let p = min(1.0, Date().timeIntervalSince(started) / holdDuration)
            holdProgress = p
            if p >= 1.0 {
                t.invalidate()
                holdTimer = nil
                holding = false
                holdProgress = 0
                didHold = true
                onStopKernel()
            }
        }
    }

    private func endHold() {
        holdTimer?.invalidate()
        holdTimer = nil
        holding = false
        holdProgress = 0
    }

    /// Disambiguate single vs double tap without relying on competing
    /// onTapGesture recognizers (which conflict with the DragGesture hold).
    private func handleTapEnd() {
        let now = Date()
        if now.timeIntervalSince(lastTapAt) < 0.30 {
            pendingSingle?.cancel()
            pendingSingle = nil
            lastTapAt = .distantPast
            onKillTask()
            return
        }
        lastTapAt = now
        let work = DispatchWorkItem {
            if self.lastTapAt == now { self.onMinimize() }
        }
        pendingSingle = work
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.30, execute: work)
    }
}
