// SPDX-License-Identifier: MIT
import UIKit
import UIKit.UIGestureRecognizerSubclass

/// Watches every touch in the window it is attached to, on the viewport and on
/// SwiftUI controls and sheets alike, and never recognises, cancels, delays or
/// prevents anything. (The SwiftUI app lifecycle ignores a UIApplication subclass
/// in NSPrincipalClass and owns its window, so neither sendEvent route is open.)
private final class TouchObserver: UIGestureRecognizer {
    var onTouches: ((UIEvent) -> Void)?

    override init(target: Any?, action: Selector?) {
        super.init(target: target, action: action)
        cancelsTouchesInView = false
        delaysTouchesBegan = false
        delaysTouchesEnded = false
        requiresExclusiveTouchType = false
    }

    override func canPrevent(_ preventedGestureRecognizer: UIGestureRecognizer) -> Bool { false }
    override func canBePrevented(by preventingGestureRecognizer: UIGestureRecognizer) -> Bool { false }

    override func touchesBegan(_ touches: Set<UITouch>, with event: UIEvent) { onTouches?(event) }
    override func touchesMoved(_ touches: Set<UITouch>, with event: UIEvent) { onTouches?(event) }
    override func touchesEnded(_ touches: Set<UITouch>, with event: UIEvent) { finish(event) }
    override func touchesCancelled(_ touches: Set<UITouch>, with event: UIEvent) { finish(event) }

    /// Once every touch is up it fails, which resets it for the next touch.
    private func finish(_ event: UIEvent) {
        onTouches?(event)
        if event.allTouches?.allSatisfy({ $0.phase == .ended || $0.phase == .cancelled }) ?? true { state = .failed }
    }
}

/// "Show Touches" (Cruth menu): a soft circle under every finger, Pencil and
/// pointer touch, so a screen recording shows what the hand did. The circles live
/// in a window of their own above everything else, which never takes a touch.
/// Menus that UIKit presents in a window of their own show no circles.
final class TouchIndicator {
    static let shared = TouchIndicator()

    var isEnabled = false {
        didSet {
            guard isEnabled != oldValue else { return }
            if isEnabled { installWindow() } else { removeWindow() }
        }
    }

    private var window: UIWindow?
    /// One observer per app window it watches.
    private var observers: [(window: UIWindow, observer: UIGestureRecognizer)] = []
    private var circles: [ObjectIdentifier: CALayer] = [:]
    private var loggedFirstCircle = false
    private static let fingerDiameter: CGFloat = 44
    private static let pencilDiameter: CGFloat = 22
    private static let fadeDuration: CFTimeInterval = 0.35

    private func show(_ event: UIEvent) {
        guard isEnabled, let window, let canvas = window.rootViewController?.view,
              let touches = event.allTouches else { return }
        CATransaction.begin()
        CATransaction.setDisableActions(true)
        for touch in touches {
            let key = ObjectIdentifier(touch)
            switch touch.phase {
            case .ended, .cancelled:
                if let circle = circles.removeValue(forKey: key) { fadeOut(circle) }
            default:
                // Window to window through screen space, so the overlay's own rotation applies.
                guard let source = touch.window else { continue }
                let point = source.convert(touch.location(in: source), to: canvas)
                if !loggedFirstCircle {
                    loggedFirstCircle = true
                    Log.input.info("Show Touches drew its first circle")
                }
                let circle = circles[key] ?? makeCircle(for: touch, in: canvas)
                circles[key] = circle
                circle.position = point
            }
        }
        CATransaction.commit()
    }

    private func makeCircle(for touch: UITouch, in canvas: UIView) -> CALayer {
        let diameter = touch.type == .pencil ? Self.pencilDiameter : Self.fingerDiameter
        let circle = CALayer()
        circle.bounds = CGRect(x: 0, y: 0, width: diameter, height: diameter)
        circle.cornerRadius = diameter / 2
        circle.backgroundColor = UIColor.white.withAlphaComponent(0.28).cgColor
        circle.borderColor = UIColor.white.withAlphaComponent(0.7).cgColor
        circle.borderWidth = 1.5
        circle.shadowColor = UIColor.black.cgColor
        circle.shadowOpacity = 0.35
        circle.shadowRadius = 3
        circle.shadowOffset = .zero
        canvas.layer.addSublayer(circle)
        return circle
    }

    /// A short fade, so a quick tap still shows on the recording.
    private func fadeOut(_ circle: CALayer) {
        CATransaction.begin()
        CATransaction.setCompletionBlock { circle.removeFromSuperlayer() }
        let fade = CABasicAnimation(keyPath: "opacity")
        fade.fromValue = 1
        fade.toValue = 0
        fade.duration = Self.fadeDuration
        circle.opacity = 0
        circle.add(fade, forKey: "fade")
        CATransaction.commit()
    }

    private func installWindow() {
        guard window == nil,
              let scene = UIApplication.shared.connectedScenes.compactMap({ $0 as? UIWindowScene }).first
        else { return }
        let overlay = PassThroughWindow(windowScene: scene)
        overlay.windowLevel = .alert + 1
        overlay.backgroundColor = .clear
        overlay.isUserInteractionEnabled = false
        overlay.overrideUserInterfaceStyle = .dark  // as the app, so the status bar keeps its look
        let root = UIViewController()
        root.view.backgroundColor = .clear
        root.view.isUserInteractionEnabled = false
        overlay.rootViewController = root
        overlay.isHidden = false  // shown, never key: the app's window keeps the keyboard and focus
        window = overlay
        for appWindow in scene.windows where appWindow !== overlay {
            let observer = TouchObserver(target: nil, action: nil)
            observer.onTouches = { [weak self] event in self?.show(event) }
            appWindow.addGestureRecognizer(observer)
            observers.append((appWindow, observer))
        }
        Log.input.info("Show Touches overlay installed")
    }

    private func removeWindow() {
        observers.forEach { $0.window.removeGestureRecognizer($0.observer) }
        observers.removeAll()
        circles.values.forEach { $0.removeFromSuperlayer() }
        circles.removeAll()
        window?.isHidden = true
        window = nil
    }
}

/// Never the target of a touch, so everything under it works as if it were not there.
private final class PassThroughWindow: UIWindow {
    override func hitTest(_ point: CGPoint, with event: UIEvent?) -> UIView? { nil }
}
