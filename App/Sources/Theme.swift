import SwiftUI

/// One adaptive semantic palette for the whole host shell.
///
/// Following Apple HIG, host chrome uses system semantic colors so it follows
/// the user's light/dark appearance automatically. The only intentionally dark
/// surface is `guestCanvas`, which is the guest's own framebuffer pixels.
enum Theme {
    static let canvas    = Color(.systemBackground)
    static let surface   = Color(.secondarySystemBackground)
    static let surfaceHi = Color(.tertiarySystemBackground)
    static let hairline  = Color(.separator)

    static let text      = Color.primary
    static let textMuted = Color.secondary
    static let textFaint = Color(.tertiaryLabel)

    static let accent    = Color.accentColor
    static let accentDim = Color.accentColor.opacity(0.12)

    static let warn      = Color.orange
    static let danger    = Color.red
    static let ok        = Color.green

    static let logGuest  = Color.purple
    static let logWarn   = Color.orange
    static let logError  = Color.red

    static let iconName     = Color.orange
    static let iconInfo     = Color.secondary
    static let iconDownload = Color.accentColor

    /// Background strictly behind guest framebuffer pixels, never behind host UI.
    static let guestCanvas = Color.black
}
