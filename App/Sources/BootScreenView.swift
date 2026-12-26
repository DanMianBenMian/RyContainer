import SwiftUI

/// Boot stage renders the **guest framebuffer** directly, with no host-drawn
/// Apple logo and no synthetic progress bar over the guest pixels.
///
/// Every pixel in the main canvas comes from `ry_engine_fb_pixels()` through
/// `GuestScreenView`. The guest display driver paints the real boot logo into
/// that buffer via the MMU framebuffer window / RY_APP_SVC_FB; until the kernel
/// reaches display init, the guest framebuffer is genuine black.
/// The thin bottom strip is host diagnostics only, outside the guest canvas.
struct BootScreenView: View {
    @ObservedObject var engine: RyContainerEngine
    @State private var guestWrote = false
    private let timer = Timer.publish(every: 0.4, on: .main, in: .common).autoconnect()

    var body: some View {
        VStack(spacing: 0) {
            GuestScreenView(showTestBadge: false)
                .frame(maxWidth: .infinity, maxHeight: .infinity)
            HStack(spacing: 8) {
                Text(guestWrote ? "客机显示已输出" : "客机显示驱动未输出")
                    .foregroundStyle(guestWrote ? Theme.ok : .white.opacity(0.55))
                Spacer(minLength: 0)
                Text("\(engine.executedInsns.formatted()) 条 · PC=0x\(String(engine.currentPC, radix: 16))")
                    .monospacedDigit()
                    .foregroundStyle(.white.opacity(0.55))
            }
            .font(.caption2)
            .padding(.horizontal, 14)
            .frame(height: 34)
            .background(Color.black)
        }
        .background(Color.black)
        .statusBarHidden(true)
        .persistentSystemOverlays(.hidden)
        .transition(.opacity)
        .onAppear(perform: refresh)
        .onReceive(timer) { _ in refresh() }
    }

    private func refresh() {
        guestWrote = ry_engine_fb_guest_output() != 0
    }
}
