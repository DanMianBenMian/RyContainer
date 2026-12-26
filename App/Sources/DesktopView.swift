import SwiftUI

/// Normal, opaque native desktop drawn by the host (NOT a simulated
/// SpringBoard, NOT a translucent overlay over the host UI). No top bar.
struct DesktopView: View {
    @ObservedObject var engine = RyContainerEngine.shared
    @ObservedObject private var data = GuestData.shared
    @Environment(\.openConsole) private var openConsole
    @State private var homeExpanded = false

    private let holdDuration: Double = 1.2

    var body: some View {
        ZStack(alignment: .trailing) {
            // Opaque wallpaper + content. Tapping empty space collapses Home.
            ZStack {
                LinearGradient(
                    colors: [Color(red: 0.09, green: 0.15, blue: 0.30),
                             Color(red: 0.14, green: 0.23, blue: 0.44)],
                    startPoint: .topLeading, endPoint: .bottomTrailing
                )
                .ignoresSafeArea()

                VStack(spacing: 0) {
                    Spacer(minLength: 0)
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
                                    .foregroundStyle(.white)
                                    .padding(.horizontal, 14)
                                    .padding(.vertical, 12)
                                    .background(Color.white.opacity(0.16),
                                                in: RoundedRectangle(cornerRadius: 12))
                                }
                                .buttonStyle(.plain)
                            }

                            LazyVGrid(columns: [GridItem(.adaptive(minimum: 92), spacing: 18)],
                                      spacing: 22) {
                                ForEach(data.apps) { app in
                                    appTile(app)
                                }
                            }
                        }
                        .padding(.horizontal, 26)
                        .padding(.top, 28)
                        .padding(.bottom, 40)
                    }

                    // Small bottom caption, not a top bar.
                    HStack(spacing: 10) {
                        Text("\(engine.executedInsns.formatted()) 条 · \(String(format: "%.1f", engine.mips)) MIPS")
                            .font(.caption2.monospacedDigit())
                            .foregroundStyle(Color.white.opacity(0.72))
                            .lineLimit(1)
                        Spacer(minLength: 0)
                        Button { openConsole.run() } label: {
                            Image(systemName: "terminal")
                                .font(.system(size: 15))
                                .foregroundStyle(Color.white.opacity(0.85))
                                .frame(width: 44, height: 44)
                        }
                        .accessibilityLabel("底层日志")
                    }
                    .padding(.horizontal, 20)
                    .padding(.bottom, 8)
                }
            }
            .contentShape(Rectangle())
            .onTapGesture {
                if homeExpanded {
                    withAnimation(.easeOut(duration: 0.18)) { homeExpanded = false }
                }
            }

            // Home key is the LAST ZStack child: always on top of desktop content.
            FloatingHomeKey(
                expanded: $homeExpanded,
                holdDuration: holdDuration,
                onMinimize: { engine.minimizeTask(); homeExpanded = false },
                onKillTask: { engine.killTask(); homeExpanded = false },
                onStopKernel: { engine.stopKernelSession(); homeExpanded = false }
            )
            .padding(.trailing, homeExpanded ? 12 : 0)
        }
    }

    private func appTile(_ app: InstalledApp) -> some View {
        let isActive = engine.activeTaskID == app.id
        let isMinimized = engine.minimizedTaskID == app.id
        return Button {
            engine.launchFromDesktop(app)
        } label: {
            VStack(spacing: 8) {
                ZStack(alignment: .topTrailing) {
                    RoundedRectangle(cornerRadius: 15, style: .continuous)
                        .fill(Color(red: 0.20, green: 0.48, blue: 0.92))
                        .frame(width: 64, height: 64)
                        .overlay(
                            Text(String(app.name.prefix(1)).uppercased())
                                .font(.system(size: 26, weight: .semibold))
                                .foregroundStyle(.white)
                        )
                    if isActive || isMinimized {
                        Circle()
                            .fill(isActive ? Color.green : Color.orange)
                            .frame(width: 12, height: 12)
                            .overlay(Circle().stroke(Color.white, lineWidth: 2))
                            .padding(3)
                    }
                }
                Text(app.name)
                    .font(.caption)
                    .fontWeight(isActive ? .semibold : .regular)
                    .foregroundStyle(.white)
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
/// Normal: a WHITE vertical bar with an oversized hit area (72 x 160 pt).
/// Tap → expands into a circular button (96 x 96 pt hit area, 60 pt visible).
/// Expanded:
///   - single tap → minimize current task and return to desktop
///   - double tap → kill current task
///   - long press → red ring progress + X, then stop the kernel
/// Tap anywhere on the empty desktop to collapse back to the white bar.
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
                        .fill(Color.white)
                        .shadow(color: .black.opacity(0.24), radius: 10, y: 3)
                    if holding {
                        Circle()
                            .trim(from: 0, to: holdProgress)
                            .stroke(Color.red, style: StrokeStyle(lineWidth: 5, lineCap: .round))
                            .rotationEffect(.degrees(-90))
                            .padding(3)
                    }
                    Image(systemName: holding ? "xmark" : "house.fill")
                        .font(.system(size: holding ? 22 : 20, weight: .semibold))
                        .foregroundStyle(holding ? Color.red : Color(red: 0.10, green: 0.20, blue: 0.42))
                        .scaleEffect(holding ? 1.12 : 1.0)
                        .animation(.easeOut(duration: 0.12), value: holding)
                }
                .frame(width: 60, height: 60)
                // Hit area larger than the visible button (ergonomics).
                .frame(width: 96, height: 96)
                .contentShape(Rectangle())
                .simultaneousGesture(
                    DragGesture(minimumDistance: 0)
                        .onChanged { _ in startHold() }
                        .onEnded { _ in
                            endHold()
                            if !didHold { handleTapEnd() }
                        }
                )
            } else {
                ZStack {
                    Capsule()
                        .fill(Color.white)
                        .frame(width: 6, height: 64)
                        .shadow(color: .black.opacity(0.25), radius: 4)
                }
                // Oversized touch target, centered on the visible bar.
                .frame(width: 72, height: 160)
                .contentShape(Rectangle())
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

    /// Disambiguate single vs double tap without competing tap recognizers.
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
