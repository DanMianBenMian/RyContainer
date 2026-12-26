import SwiftUI

/// Renders the guest framebuffer as a live image.
///
/// Every pixel comes from `ry_engine_fb_pixels()`: the guest display driver
/// writes into that RGBA8888 buffer via the MMU framebuffer window or
/// RY_APP_SVC_FB. The host draws no Apple logo and no synthetic boot screen.
/// No Metal needed: a CGImage backed by the copied bytes is enough for a
/// 1024x768 screen at interactive refresh.
struct GuestScreenView: View {
    var showTestBadge: Bool = true
    @State private var image: UIImage?
    @State private var isTest = false
    private let timer = Timer.publish(every: 1.0 / 15.0, on: .main, in: .common).autoconnect()

    var body: some View {
        ZStack {
            Theme.guestCanvas.ignoresSafeArea()
            if let image {
                Image(uiImage: image)
                    .resizable()
                    .scaledToFit()
                    .frame(maxWidth: .infinity, maxHeight: .infinity)
            }
            if showTestBadge && isTest {
                VStack(spacing: 6) {
                    Image(systemName: "display")
                        .font(.system(size: 24))
                    Text("客机显示测试图案")
                        .font(.subheadline.weight(.medium))
                    Text("仅用于验证 framebuffer 回读链路")
                        .font(.caption2)
                        .foregroundStyle(.secondary)
                }
                .foregroundStyle(.primary)
                .multilineTextAlignment(.center)
                .padding(.horizontal, 20)
                .padding(.vertical, 14)
                .background(.regularMaterial, in: RoundedRectangle(cornerRadius: 14))
            }
        }
        .onAppear(perform: refresh)
        .onReceive(timer) { _ in refresh() }
    }

    private func refresh() {
        guard let base = ry_engine_fb_pixels() else { return }
        let w = Int(ry_engine_fb_width())
        let h = Int(ry_engine_fb_height())
        let count = w * h * 4

        // Copy C bytes into a CFData so the CGImage owns its storage.
        guard let data = CFDataCreate(nil, base, count),
              let provider = CGDataProvider(data: data) else { return }
        let colorSpace = CGColorSpaceCreateDeviceRGB()
        let imageInfo = CGBitmapInfo(rawValue: CGImageAlphaInfo.premultipliedLast.rawValue)
        guard let cg = CGImage(width: w, height: h,
                               bitsPerComponent: 8, bitsPerPixel: 32,
                               bytesPerRow: w * 4,
                               space: colorSpace, bitmapInfo: imageInfo,
                               provider: provider, decode: nil,
                               shouldInterpolate: false, intent: .defaultIntent) else { return }
        self.image = UIImage(cgImage: cg)
        self.isTest = ry_engine_fb_is_test() != 0
    }
}
