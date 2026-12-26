import SwiftUI

/// Renders the guest framebuffer as a live image and, when `acceptsInput` is
/// set, forwards touches into the guest SpringBoard input queue.
///
/// Every pixel comes from `ry_engine_fb_pixels()`: the guest display driver
/// writes into that RGBA8888 buffer via the MMU framebuffer window or
/// RY_APP_SVC_FB. The host draws no Apple logo and no synthetic boot screen.
/// Touch coordinates are inverse-mapped through the same `scaledToFit` letterbox
/// used by the image, so guest hit testing matches what the user sees.
struct GuestScreenView: View {
    var showTestBadge: Bool = true
    var acceptsInput: Bool = false
    @State private var image: UIImage?
    @State private var isTest = false
    @State private var touchDown = false
    private let timer = Timer.publish(every: 1.0 / 15.0, on: .main, in: .common).autoconnect()

    var body: some View {
        GeometryReader { geo in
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
                if acceptsInput {
                    Color.clear
                        .contentShape(Rectangle())
                        .gesture(
                            DragGesture(minimumDistance: 0, coordinateSpace: .local)
                                .onChanged { value in
                                    let p = guestPoint(value.location, in: geo.size)
                                    if !touchDown {
                                        touchDown = true
                                        ry_engine_desktop_touch(UInt32(p.x), UInt32(p.y), RY_TOUCH_DOWN, 1)
                                    } else {
                                        ry_engine_desktop_touch(UInt32(p.x), UInt32(p.y), RY_TOUCH_MOVE, 1)
                                    }
                                }
                                .onEnded { value in
                                    let p = guestPoint(value.location, in: geo.size)
                                    touchDown = false
                                    ry_engine_desktop_touch(UInt32(p.x), UInt32(p.y), RY_TOUCH_UP, 1)
                                }
                        )
                }
            }
        }
        .onAppear(perform: refresh)
        .onReceive(timer) { _ in refresh() }
    }

    private func guestPoint(_ p: CGPoint, in size: CGSize) -> CGPoint {
        let fw = CGFloat(ry_engine_fb_width())
        let fh = CGFloat(ry_engine_fb_height())
        guard fw > 0, fh > 0 else { return .zero }
        let scale = min(size.width / fw, size.height / fh)
        guard scale > 0 else { return .zero }
        let ox = (size.width - fw * scale) * 0.5
        let oy = (size.height - fh * scale) * 0.5
        let x = min(max((p.x - ox) / scale, 0), fw - 1)
        let y = min(max((p.y - oy) / scale, 0), fh - 1)
        return CGPoint(x: x, y: y)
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
