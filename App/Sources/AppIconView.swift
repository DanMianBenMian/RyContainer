import SwiftUI
import UIKit

/// Renders the real icon extracted from the imported IPA (Icon.png), with a
/// neutral placeholder only when an IPA has no icon at all.
struct AppIconView: View {
    let app: InstalledApp
    let size: CGFloat

    var body: some View {
        ZStack {
            if let image = iconImage {
                Image(uiImage: image)
                    .resizable()
                    .scaledToFill()
                    .frame(width: size, height: size)
                    .clipShape(RoundedRectangle(cornerRadius: size * 0.223, style: .continuous))
            } else {
                RoundedRectangle(cornerRadius: size * 0.223, style: .continuous)
                    .fill(Theme.accentDim)
                    .frame(width: size, height: size)
                    .overlay(
                        Image(systemName: "app.fill")
                            .font(.system(size: size * 0.42))
                            .foregroundStyle(Theme.accent)
                    )
            }
        }
    }

    private var iconImage: UIImage? {
        guard let url = GuestData.shared.iconURL(for: app) else { return nil }
        return UIImage(contentsOfFile: url.path)
    }
}
