import CoreGraphics
import simd

/// Turntable camera around a target point (PRD N-01). Right-handed, Y up,
/// Metal clip space (depth 0...1). Perspective or orthographic.
struct OrbitCamera: Equatable {
    var target = SIMD3<Float>(0, 0, 0)
    var distance: Float = 3.2
    var yaw: Float = 0
    var pitch: Float = 0.15
    var fovY: Float = 40 * .pi / 180
    var aspect: Float = 1
    private(set) var orthographic = false
    /// Half the view height in world units while orthographic; pinch scales it.
    var orthoHalfHeight: Float = 1.2

    /// Unit vector from the target toward the eye.
    private var back: SIMD3<Float> {
        let cp = cos(pitch)
        return SIMD3(cp * sin(yaw), sin(pitch), cp * cos(yaw))
    }

    /// Orthographic views keep the eye far behind the target (a hundred view
    /// heights), so the whole model lies in front of it however the view is
    /// zoomed; that also makes the eye a usable ray origin for the shaders.
    private var eyeDistance: Float { orthographic ? max(distance, 100 * orthoHalfHeight) : distance }

    var eye: SIMD3<Float> { target + back * eyeDistance }
    var forward: SIMD3<Float> { -back }
    /// From yaw alone, so it stays defined looking straight down or up (Top and Bottom views).
    var right: SIMD3<Float> { SIMD3(cos(yaw), 0, -sin(yaw)) }
    var up: SIMD3<Float> { simd_cross(right, forward) }

    var viewMatrix: float4x4 {
        let x = right, y = up, z = back, e = eye
        return float4x4(columns: (
            SIMD4(x.x, y.x, z.x, 0),
            SIMD4(x.y, y.y, z.y, 0),
            SIMD4(x.z, y.z, z.z, 0),
            SIMD4(-simd_dot(x, e), -simd_dot(y, e), -simd_dot(z, e), 1)
        ))
    }
    var projectionMatrix: float4x4 {
        orthographic
            ? .orthographic(halfHeight: orthoHalfHeight, aspect: aspect, near: 0, far: eyeDistance * 2)
            : .perspective(fovY: fovY, aspect: aspect, near: max(0.001, distance * 0.01), far: distance * 100)
    }
    var viewProjection: float4x4 { projectionMatrix * viewMatrix }

    /// The perspective distance that shows the target at the current scale.
    var equivalentDistance: Float { orthographic ? orthoHalfHeight / tan(fovY / 2) : distance }

    mutating func orbit(dx: Float, dy: Float) {
        yaw -= dx * 0.008
        pitch = min(max(pitch + dy * 0.008, -.pi / 2), .pi / 2)
    }

    /// Moves the target so the surface under the fingers follows them.
    mutating func pan(dx: Float, dy: Float, viewHeight: Float) {
        let halfHeight = orthographic ? orthoHalfHeight : distance * tan(fovY / 2)
        let worldPerPoint = 2 * halfHeight / max(viewHeight, 1)
        target += (-right * dx + up * dy) * worldPerPoint
    }

    /// Dollies in perspective; scales the view in orthographic.
    mutating func zoom(by scale: Float) {
        if orthographic {
            orthoHalfHeight = min(max(orthoHalfHeight / max(scale, 0.01), 0.001), 100)
        } else {
            distance = min(max(distance / max(scale, 0.01), 0.02), 200)
        }
    }

    mutating func frame(center: SIMD3<Float>, radius: Float) {
        target = center
        distance = max(radius, 0.01) / sin(fovY / 2) * 1.15
        orthoHalfHeight = distance * tan(fovY / 2)
    }

    /// Switches projection keeping the target plane at the same scale on screen.
    mutating func setOrthographic(_ on: Bool) {
        guard on != orthographic else { return }
        if on {
            orthoHalfHeight = distance * tan(fovY / 2)
        } else {
            distance = min(max(orthoHalfHeight / tan(fovY / 2), 0.02), 200)
        }
        orthographic = on
    }

    /// World-space ray through a point in view coordinates. It starts on the near
    /// plane: at the eye in perspective, on the eye's plane in orthographic.
    func ray(through point: CGPoint, viewSize: CGSize) -> (origin: SIMD3<Float>, direction: SIMD3<Float>) {
        let x = Float(2 * point.x / max(viewSize.width, 1) - 1)
        let y = Float(1 - 2 * point.y / max(viewSize.height, 1))
        let inverse = viewProjection.inverse
        let near = inverse * SIMD4<Float>(x, y, 0, 1)
        let far = inverse * SIMD4<Float>(x, y, 1, 1)
        let n = SIMD3(near.x, near.y, near.z) / near.w
        let f = SIMD3(far.x, far.y, far.z) / far.w
        return (n, simd_normalize(f - n))
    }

    /// The line of sight that ends at p: from the eye in perspective, along the
    /// view direction from the eye's plane in orthographic.
    func sightLine(to p: SIMD3<Float>) -> (origin: SIMD3<Float>, direction: SIMD3<Float>, length: Float) {
        if orthographic {
            let length = simd_dot(p - eye, forward)
            return (p - forward * length, forward, length)
        }
        let offset = p - eye
        let length = simd_length(offset)
        return (eye, length > 0 ? offset / length : forward, length)
    }

    /// View coordinates of a world point, or nil when it is behind the camera.
    func project(_ p: SIMD3<Float>, viewSize: CGSize) -> CGPoint? {
        let clip = viewProjection * SIMD4<Float>(p.x, p.y, p.z, 1)
        guard clip.w > 0 else { return nil }
        let ndc = SIMD2(clip.x, clip.y) / clip.w
        return CGPoint(x: CGFloat(ndc.x + 1) / 2 * viewSize.width,
                       y: CGFloat(1 - ndc.y) / 2 * viewSize.height)
    }

    /// The camera part way from self to other (t in 0...1), turning the short way round.
    func interpolated(to other: OrbitCamera, t: Float) -> OrbitCamera {
        var c = other
        var turn = (other.yaw - yaw).truncatingRemainder(dividingBy: 2 * .pi)
        if turn > .pi { turn -= 2 * .pi } else if turn < -.pi { turn += 2 * .pi }
        c.yaw = yaw + turn * t
        c.pitch = pitch + (other.pitch - pitch) * t
        c.target = target + (other.target - target) * t
        c.distance = distance + (other.distance - distance) * t
        c.orthoHalfHeight = orthoHalfHeight + (other.orthoHalfHeight - orthoHalfHeight) * t
        return c
    }
}

extension float4x4 {
    static func perspective(fovY: Float, aspect: Float, near: Float, far: Float) -> float4x4 {
        let ys = 1 / tan(fovY * 0.5)
        let xs = ys / max(aspect, 0.0001)
        let zs = far / (near - far)
        return float4x4(columns: (
            SIMD4(xs, 0, 0, 0),
            SIMD4(0, ys, 0, 0),
            SIMD4(0, 0, zs, -1),
            SIMD4(0, 0, zs * near, 0)
        ))
    }

    static func orthographic(halfHeight: Float, aspect: Float, near: Float, far: Float) -> float4x4 {
        let ys = 1 / max(halfHeight, 1e-6)
        let xs = ys / max(aspect, 0.0001)
        let zs = 1 / (near - far)
        return float4x4(columns: (
            SIMD4(xs, 0, 0, 0),
            SIMD4(0, ys, 0, 0),
            SIMD4(0, 0, zs, 0),
            SIMD4(0, 0, zs * near, 1)
        ))
    }
}
