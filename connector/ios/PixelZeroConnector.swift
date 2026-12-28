import Foundation
#if canImport(UIKit)
import UIKit
#endif

/// Default PixelZero iOS Connector Bridge (Swift).
/// Exposed to Objective-C++ (`pixelzero_ios_bridge.mm`) via `@objc`.
@objc public final class PixelZeroConnector: NSObject {
    @objc public static func deviceLabel() -> String {
        #if canImport(UIKit)
        return "\(UIDevice.current.systemName) \(UIDevice.current.systemVersion)"
        #else
        return "iOS"
        #endif
    }

    @objc public static func triggerHapticLight() {
        #if canImport(UIKit)
        DispatchQueue.main.async {
            let gen = UIImpactFeedbackGenerator(style: .light)
            gen.impactOccurred()
        }
        #endif
    }

    @objc public static func securityScopedBookmarkPlaceholder(mimeType: String) -> String {
        return "bookmark://pixelzero.ios.security-scoped/\(mimeType)"
    }
}
