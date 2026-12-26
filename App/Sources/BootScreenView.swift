import SwiftUI

/// Real-iOS style boot stage: black screen, white Apple silhouette, thin
/// progress bar. Driven by the kernel's actual executed instruction count so
/// the bar tracks real boot progress rather than a fake timer.
struct BootScreenView: View {
    @ObservedObject var engine: RyContainerEngine

    private var progress: Double {
        let gate = Double(ry_engine_get_boot_gate())
        guard gate > 0 else { return 0 }
        return min(0.98, Double(engine.executedInsns) / gate)
    }

    var body: some View {
        ZStack {
            Color.black.ignoresSafeArea()
            VStack(spacing: 0) {
                Spacer()
                AppleLogo()
                    .fill(.white)
                    .frame(width: 86, height: 102)
                Spacer().frame(height: 88)
                ProgressView(value: progress)
                    .progressViewStyle(LinearProgressViewStyle(tint: .white))
                    .frame(width: 178)
                    .opacity(0.92)
                Spacer().frame(height: 20)
                Text("正在启动 iPadOS 27b2")
                    .font(.footnote)
                    .foregroundStyle(.white.opacity(0.55))
            }
            .padding(.bottom, 40)
        }
        .statusBarHidden(true)
        .persistentSystemOverlays(.hidden)
        .transition(.opacity)
    }
}

/// Stylized Apple silhouette in a 100x120 coordinate space.
private struct AppleLogo: Shape {
    func path(in rect: CGRect) -> Path {
        var p = Path()
        let sx = rect.width / 100
        let sy = rect.height / 120
        func pt(_ x: CGFloat, _ y: CGFloat) -> CGPoint {
            CGPoint(x: rect.minX + x * sx, y: rect.minY + y * sy)
        }
        // Leaf
        p.move(to: pt(53, 24))
        p.addCurve(to: pt(65, 9), control1: pt(54, 12), control2: pt(60, 7))
        p.addCurve(to: pt(78, 23), control1: pt(72, 9), control2: pt(80, 17))
        p.addCurve(to: pt(53, 24), control1: pt(76, 29), control2: pt(65, 30))
        // Body
        p.move(to: pt(49, 36))
        p.addCurve(to: pt(28, 44), control1: pt(36, 34), control2: pt(24, 39))
        p.addCurve(to: pt(20, 66), control1: pt(24, 51), control2: pt(22, 58))
        p.addCurve(to: pt(36, 96), control1: pt(18, 80), control2: pt(26, 93))
        p.addCurve(to: pt(50, 100), control1: pt(41, 99), control2: pt(46, 100))
        p.addCurve(to: pt(63, 96), control1: pt(55, 100), control2: pt(59, 99))
        p.addCurve(to: pt(80, 66), control1: pt(76, 93), control2: pt(83, 80))
        p.addCurve(to: pt(72, 44), control1: pt(79, 58), control2: pt(77, 50))
        p.addCurve(to: pt(49, 36), control1: pt(66, 39), control2: pt(57, 34))
        return p
    }
}
