import Combine
import Foundation
import simd
import SwiftUI
import UniformTypeIdentifiers

/// Brushes offered in the palette, mapped onto the core's C enum.
enum BrushKind: String, CaseIterable, Identifiable {
    case clay, standard, inflate, smooth, flatten, pinch, crease, grab, mask

    var id: String { rawValue }
    var title: String { rawValue.capitalized }

    var symbol: String {
        switch self {
        case .clay: return "hand.draw"
        case .standard: return "paintbrush.pointed"
        case .inflate: return "circle.circle"
        case .smooth: return "drop"
        case .flatten: return "square.3.layers.3d.down.right"
        case .pinch: return "arrow.down.right.and.arrow.up.left"
        case .crease: return "scribble"
        case .grab: return "hand.raised"
        case .mask: return "theatermasks"
        }
    }

    var core: CruthBrushType {
        switch self {
        case .clay: return CRUTH_BRUSH_CLAY
        case .standard: return CRUTH_BRUSH_STANDARD
        case .inflate: return CRUTH_BRUSH_INFLATE
        case .smooth: return CRUTH_BRUSH_SMOOTH
        case .flatten: return CRUTH_BRUSH_FLATTEN
        case .pinch: return CRUTH_BRUSH_PINCH
        case .crease: return CRUTH_BRUSH_CREASE
        case .grab: return CRUTH_BRUSH_GRAB
        case .mask: return CRUTH_BRUSH_MASK
        }
    }
}

/// What a Pencil stroke does.
enum WorkMode: String, CaseIterable, Identifiable {
    case sculpt, guides, retopo, uv
    var id: String { rawValue }
    var title: String {
        switch self {
        case .sculpt: return "Sculpt"
        case .guides: return "Guides"
        case .retopo: return "Retopo"
        case .uv: return "UV"
        }
    }
}

/// How the viewport shades the mesh. Display only: never touches the document.
enum ShadingMode: String, CaseIterable, Identifiable {
    case lit, flat, xray, normals
    var id: String { rawValue }
    var title: String {
        switch self {
        case .lit: return "Lit"
        case .flat: return "Flat"
        case .xray: return "X-Ray"
        case .normals: return "Normals"
        }
    }
}

enum RetopoTool: String, CaseIterable, Identifiable {
    case contour, strip, quadPen, slideLoop, insertLoop, loopAround, tweak, delete
    var id: String { rawValue }
    var title: String {
        switch self {
        case .contour: return "Contour"
        case .strip: return "Strip"
        case .quadPen: return "Quad Pen"
        case .slideLoop: return "Slide Loop"
        case .insertLoop: return "Insert Loop"
        case .loopAround: return "Loop Around"
        case .tweak: return "Tweak"
        case .delete: return "Delete"
        }
    }

    /// How a touch drives the tool: a stroke on the surface, a tap, or a drag.
    enum Input { case stroke, tap, drag }

    var input: Input {
        switch self {
        case .contour, .strip, .loopAround: return .stroke
        case .quadPen, .insertLoop, .delete: return .tap
        case .slideLoop, .tweak: return .drag
        }
    }
}

/// Starting shapes for New Sculpt.
enum StartShape: String, CaseIterable, Identifiable {
    case sphere, cube
    var id: String { rawValue }
    var title: String { rawValue.capitalized }
    var symbol: String { self == .sphere ? "circle" : "cube" }
}

/// How a brush fades from its centre to its rim, mapped onto the core's C enum.
enum BrushFalloff: String, CaseIterable, Identifiable {
    case smooth, sphere, linear, sharp, constant
    var id: String { rawValue }
    var title: String { rawValue.capitalized }

    var core: CruthFalloff {
        switch self {
        case .smooth: return CRUTH_FALLOFF_SMOOTH
        case .sphere: return CRUTH_FALLOFF_SPHERE
        case .linear: return CRUTH_FALLOFF_LINEAR
        case .sharp: return CRUTH_FALLOFF_SHARP
        case .constant: return CRUTH_FALLOFF_CONSTANT
        }
    }
}

/// World axes, numbered as the core's radial_axis.
enum Axis: Int, CaseIterable, Identifiable {
    case x, y, z
    var id: Int { rawValue }
    var title: String { ["X", "Y", "Z"][rawValue] }
}

/// The View menu's fixed directions. Front looks along -Z, so the default sphere's
/// +Z side faces the viewer.
enum ViewPreset: String, CaseIterable, Identifiable {
    case front, back, left, right, top, bottom
    var id: String { rawValue }
    var title: String { rawValue.capitalized }

    var yaw: Float {
        switch self {
        case .front, .top, .bottom: return 0
        case .back: return .pi
        case .left: return -.pi / 2
        case .right: return .pi / 2
        }
    }

    var pitch: Float {
        switch self {
        case .top: return .pi / 2
        case .bottom: return -.pi / 2
        default: return 0
        }
    }
}

/// A View menu request for the viewport: a preset, or nil for Frame All. The
/// serial makes a repeat of the same request a change the viewport sees.
struct ViewRequest: Equatable {
    var preset: ViewPreset?
    var serial: Int
}

enum MeshFileFormat: String, CaseIterable, Identifiable {
    case obj, stl, ply
    var id: String { rawValue }
    var contentType: UTType {
        switch self {
        case .obj: return .cruthOBJ
        case .stl: return .cruthSTL
        case .ply: return .cruthPLY
        }
    }
}

extension UTType {
    static let cruthOBJ = UTType("public.geometry-definition-format") ?? UTType(filenameExtension: "obj") ?? .data
    static let cruthSTL = UTType("public.standard-tesselated-geometry-format") ?? UTType(filenameExtension: "stl") ?? .data
    static let cruthPLY = UTType("public.polygon-file-format") ?? UTType(filenameExtension: "ply") ?? .data
}

/// Owns the core document and the brush state the UI edits. Every geometry
/// operation goes through the C API in `cruth.h`.
final class SculptSession: ObservableObject {
    private(set) var document: OpaquePointer?

    @Published var brush: BrushKind = .clay {
        didSet { if brush != oldValue { Log.input.info("Brush \(brush.title)") } }
    }
    @Published var radius: Float = 0.12
    @Published var strength: Float = 0.5
    @Published var invert = false
    @Published var pressureSize = false

    // Symmetry and falloff, remembered between launches (see remember(_:_:)).
    @Published var symmetryX = true {
        didSet { if symmetryX != oldValue { remember(symmetryX, Self.symmetryXKey, "Mirror X") } }
    }
    @Published var symmetryY = false {
        didSet { if symmetryY != oldValue { remember(symmetryY, Self.symmetryYKey, "Mirror Y") } }
    }
    @Published var symmetryZ = false {
        didSet { if symmetryZ != oldValue { remember(symmetryZ, Self.symmetryZKey, "Mirror Z") } }
    }
    /// Radial copies of each dab round radialAxis; 1 is off.
    @Published var radialCount = 1 {
        didSet { if radialCount != oldValue { remember(radialCount, Self.radialCountKey, "Radial") } }
    }
    @Published var radialAxis: Axis = .y {
        didSet { if radialAxis != oldValue { remember(radialAxis.rawValue, Self.radialAxisKey, "Radial axis") } }
    }
    @Published var falloff: BrushFalloff = .smooth {
        didSet { if falloff != oldValue { remember(falloff.rawValue, Self.falloffKey, "Falloff") } }
    }

    // Recording aids, remembered between launches.
    @Published var showTouches = false {
        didSet { if showTouches != oldValue { remember(showTouches, Self.showTouchesKey, "Show Touches") } }
    }
    @Published var hideInterface = false {
        didSet { if hideInterface != oldValue { remember(hideInterface, Self.hideInterfaceKey, "Hide Interface") } }
    }

    // View menu: projection and preset requests for the viewport, which owns the camera.
    @Published var orthographic = false {
        didSet { if orthographic != oldValue { Log.input.info("Projection \(orthographic ? "orthographic" : "perspective")") } }
    }
    @Published private(set) var viewRequest = ViewRequest(preset: nil, serial: 0)
    @Published var fingerSculpting = false {
        didSet { if fingerSculpting != oldValue { Log.input.info("Finger sculpting \(fingerSculpting ? "on" : "off")") } }
    }

    @Published private(set) var canUndo = false
    @Published private(set) var canRedo = false
    @Published private(set) var vertexCount = 0
    @Published private(set) var triangleCount = 0
    @Published private(set) var level = 0
    @Published private(set) var levelCount = 1
    @Published var lockBaseLevel = false {
        didSet {
            guard let document else { return }
            cruth_document_set_base_locked(document, lockBaseLevel)
            if lockBaseLevel != oldValue { markDirty() }  // projects keep it
        }
    }
    @Published var message: String?

    // Viewport display, remembered between launches (UserDefaults, so a
    // launch argument such as `-displayShading lit` overrides it).
    @Published var shading: ShadingMode = .lit {
        didSet { if shading != oldValue { persistDisplay("Shading \(shading.title)") } }
    }
    @Published var wireframe = false {
        didSet { if wireframe != oldValue { persistDisplay("Wireframe \(wireframe ? "on" : "off")") } }
    }
    private static let shadingKey = "displayShading"
    private static let wireframeKey = "displayWireframe"
    /// Launch arguments (the UI tests) pin the display; changes made then are not saved.
    private static let displayPinned: Bool = {
        let arguments = UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)
        return arguments[shadingKey] != nil || arguments[wireframeKey] != nil
    }()
    private static let symmetryXKey = "brushSymmetryX"
    private static let symmetryYKey = "brushSymmetryY"
    private static let symmetryZKey = "brushSymmetryZ"
    private static let radialCountKey = "brushRadialCount"
    private static let radialAxisKey = "brushRadialAxis"
    private static let falloffKey = "brushFalloff"
    private static let showTouchesKey = "showTouches"
    private static let hideInterfaceKey = "hideInterface"
    private static let uvTilesKey = "uvTiles"
    /// True while a long command runs off the main thread; input is ignored meanwhile.
    @Published private(set) var isBusy = false
    @Published private(set) var busyLabel = ""

    // Guides (PRD R-02) and retopology (PRD T-01..T-06).
    @Published private(set) var mode: WorkMode = .sculpt
    @Published private(set) var guideStrokes: [[SIMD3<Float>]] = []
    @Published var keepDetail = true
    @Published var retopoTool: RetopoTool = .contour {
        didSet {
            if oldValue == .quadPen, retopoTool != .quadPen { liftQuadPen() }
            if retopoTool != oldValue { Log.input.info("Retopo tool \(retopoTool.title)") }
        }
    }
    @Published var loopVertices = 12
    @Published var stripWidth: Float = 0.1
    @Published var stripSegments = 6
    @Published private(set) var retopoStats = CruthRetopoStats()
    @Published private(set) var retopoEdges: [SIMD3<Float>] = []  // pairs of edge endpoints
    @Published private(set) var retopoCanUndo = false
    @Published private(set) var retopoCanRedo = false
    @Published private(set) var quadPenPending: [SIMD3<Float>] = []
    /// Mirror X: the cage is built on one side; stats and Apply use it mirrored across x = 0.
    @Published var mirrorX = false {
        didSet {
            guard mirrorX != oldValue else { return }
            Log.input.info("Retopo Mirror X \(mirrorX ? "on" : "off")")
            if let retopo { cruth_retopo_set_mirror_x(retopo, mirrorX, 0) }
            refreshRetopo()
        }
    }
    @Published private(set) var retopoMirrorEdges: [SIMD3<Float>] = []  // pairs, the mirrored half only
    @Published private(set) var retopoPoles: [SIMD3<Float>] = []        // PRD T-05 markers
    @Published private(set) var retopoNonQuads: [SIMD3<Float>] = []     // centroids of non-quad faces
    private var retopo: OpaquePointer?

    /// Undo and redo act on the cage while a retopology is open, else on the document.
    var undoAvailable: Bool { retopo != nil ? retopoCanUndo : canUndo }
    var redoAvailable: Bool { retopo != nil ? retopoCanRedo : canRedo }

    /// Bumped when a new mesh replaces the old one, so the viewport can re-frame.
    @Published private(set) var documentGeneration = 0

    // UV and bake stage (PRD U-01..U-04, K-01, K-02); the behaviour, and the only writes
    // to the state below the settings, are in UVStage.swift.
    @Published var seamErase = false
    @Published var uvSurface: UVSurface = .plain
    @Published var bakeNormal = true
    @Published var bakeHeight = true
    @Published var bakeAO = true
    /// Optional extras for texturing (edge wear, crease dirt); off until asked for.
    @Published var bakeCurvature = false
    @Published var bakeCavity = false
    @Published var bakeSize = 2048
    /// UDIM tiles the next unwrap packs into (1...4), remembered between launches.
    @Published var uvTiles = 1 {
        didSet { if uvTiles != oldValue { remember(uvTiles, Self.uvTilesKey, "UV tiles") } }
    }
    @Published var seamCount = 0
    @Published var seamSegments: [SIMD3<Float>] = []  // pairs of edge endpoints, level 0
    @Published var uvStale = false
    @Published var unwrapStats: CruthUnwrapStats?
    /// Which UVs are stored (nil: none); see UVIdentity.
    @Published var uvIdentity: UVIdentity?
    @Published var uvLayout: UVLayout?
    @Published var bakeReport: CruthBakeReport?
    /// Bumped whenever the bake handle changes, so the renderer re-uploads its textures.
    @Published var bakeSerial = 0
    /// Owned here; read on the main thread, or by one background command at a time.
    var bake: OpaquePointer?
    var bakeIdentity: UVIdentity?
    var uvRevisionSeen: (generation: Int, revision: UInt64)?
    var uvLayoutSerial = 0
    /// The level UV mode left on entry, and the document undo steps made since.
    var uvEntryLevel = 0
    var uvStepsSinceEntry = 0

    private var brushBeforeSqueeze: BrushKind?
    private var memoryWarningObserver: NSObjectProtocol?
    /// Only the first failing call of a stroke is logged, so a broken stroke cannot flood the log.
    private var strokeFailureLogged = false

    init() {
        let defaults = UserDefaults.standard
        shading = defaults.string(forKey: Self.shadingKey).flatMap(ShadingMode.init(rawValue:)) ?? .lit
        wireframe = defaults.bool(forKey: Self.wireframeKey)
        symmetryX = defaults.object(forKey: Self.symmetryXKey) as? Bool ?? true
        symmetryY = defaults.bool(forKey: Self.symmetryYKey)
        symmetryZ = defaults.bool(forKey: Self.symmetryZKey)
        radialCount = min(max(defaults.object(forKey: Self.radialCountKey) as? Int ?? 1, 1), 16)
        radialAxis = (defaults.object(forKey: Self.radialAxisKey) as? Int).flatMap(Axis.init(rawValue:)) ?? .y
        falloff = defaults.string(forKey: Self.falloffKey).flatMap(BrushFalloff.init(rawValue:)) ?? .smooth
        showTouches = defaults.bool(forKey: Self.showTouchesKey)
        hideInterface = defaults.bool(forKey: Self.hideInterfaceKey)
        uvTiles = min(max(defaults.integer(forKey: Self.uvTilesKey), 1), 4)  // 0 when unset
        autosaveStore.prepare()
        if !restoreAutosave() { loadDefaultSphere() }
        memoryWarningObserver = NotificationCenter.default.addObserver(
            forName: UIApplication.didReceiveMemoryWarningNotification, object: nil, queue: .main
        ) { [weak self] _ in
            guard let self else { return }
            Log.session.error("Memory warning with \(self.vertexCount) vertices, \(self.triangleCount) triangles, " +
                              "level \(self.level) of \(self.levelCount - 1), busy: \(self.isBusy)")
        }
    }

    deinit {
        if let memoryWarningObserver { NotificationCenter.default.removeObserver(memoryWarningObserver) }
        if let retopo { cruth_retopo_destroy(retopo) }
        if let bake { cruth_bake_destroy(bake) }
        if let document { cruth_document_destroy(document) }
    }

    private func persistDisplay(_ change: String) {
        Log.input.info(change)
        guard !Self.displayPinned else { return }
        UserDefaults.standard.set(shading.rawValue, forKey: Self.shadingKey)
        UserDefaults.standard.set(wireframe, forKey: Self.wireframeKey)
    }

    /// Saves one setting. A launch argument for its key (the UI tests pass them)
    /// overrides the saved value, so a change made then is not saved either.
    private func remember(_ value: Any, _ key: String, _ name: String) {
        Log.input.info("\(name) \(String(describing: value))")
        guard UserDefaults.standard.volatileDomain(forName: UserDefaults.argumentDomain)[key] == nil else { return }
        UserDefaults.standard.set(value, forKey: key)
    }

    /// Asks the viewport for a preset direction, or nil to frame the model as at launch.
    func requestView(_ preset: ViewPreset?) {
        Log.input.info("View \(preset?.title ?? "Frame All")")
        viewRequest = ViewRequest(preset: preset, serial: viewRequest.serial + 1)
    }

    // MARK: Modes, guides and retopology

    func setMode(_ newMode: WorkMode) {
        guard !isBusy, newMode != mode else { return }
        Log.input.info("Mode \(mode.title) -> \(newMode.title)")
        if inStroke { endStroke() }  // a sculpt stroke still under a finger ends here
        if mode == .retopo { cancelRetopo() }
        if mode == .uv { leaveUVMode() }
        if newMode == .uv { enterUVMode() }
        if newMode == .retopo {
            guard let document else { return }
            var handle: OpaquePointer?
            let status = cruth_retopo_begin(document, &handle)
            guard status == CRUTH_OK, let handle else {
                report(status, "Begin retopo")
                return
            }
            retopo = handle
            cruth_retopo_set_mirror_x(handle, mirrorX, 0)
            refreshRetopo(edited: false)
        }
        mode = newMode
    }

    /// A finished Pencil stroke in Guides or Retopo mode, as points on the surface.
    func completePath(_ points: [SIMD3<Float>], viewDirection: SIMD3<Float>) {
        guard points.count >= 2, !isBusy else { return }
        switch mode {
        case .sculpt, .uv:  // UV strokes go to seamPath
            return
        case .guides:
            guideStrokes.append(points)
            markDirty()  // projects keep guides
        case .retopo:
            guard let retopo else { return }
            let stroke = points.map { CruthVec3(x: $0.x, y: $0.y, z: $0.z) }
            let view = CruthVec3(x: viewDirection.x, y: viewDirection.y, z: viewDirection.z)
            let status: CruthStatus = stroke.withUnsafeBufferPointer { buffer in
                switch retopoTool {
                case .contour:
                    return cruth_retopo_add_contour(retopo, buffer.baseAddress, UInt32(buffer.count),
                                                    Int32(loopVertices), view)
                case .strip:
                    return cruth_retopo_add_strip(retopo, buffer.baseAddress, UInt32(buffer.count),
                                                  stripWidth, Int32(stripSegments))
                case .loopAround:
                    var loop: UInt32 = 0
                    let status = cruth_retopo_insert_loop_around(retopo, buffer.baseAddress, UInt32(buffer.count), &loop)
                    if status == CRUTH_OK { flash("Loop of \(loop) vertices added") }
                    return status
                case .quadPen, .slideLoop, .insertLoop, .tweak, .delete:
                    return CRUTH_OK  // tap and drag tools take no strokes
                }
            }
            if status != CRUTH_OK {
                if retopoTool == .loopAround { flash(status) } else { report(status, "Retopo \(retopoTool.title)") }
            }
            refreshRetopo()
        }
    }

    /// Quad pen (PRD T-02): one tap on the surface. The 4th tap makes a quad,
    /// then every 2 more chain the next one.
    func quadPenTap(at point: SIMD3<Float>) {
        guard let retopo, !isBusy else { return }
        var result = CruthQuadPenResult()
        let status = cruth_retopo_quad_pen_tap(retopo, CruthVec3(x: point.x, y: point.y, z: point.z), &result)
        if status != CRUTH_OK { flash(status) }
        refreshRetopo()
    }

    /// Ends the quad-pen chain, so the next tap starts a new quad.
    func liftQuadPen() {
        guard let retopo else { return }
        cruth_retopo_quad_pen_lift(retopo)
        refreshRetopo()
    }

    /// Picks the cage edge nearest to point and starts sliding its loop. Returns
    /// the slide axis (how far t = 1 moves the edge), or nil when nothing slides.
    func beginSlideLoop(near point: SIMD3<Float>) -> SIMD3<Float>? {
        guard let retopo, !isBusy, let edge = nearestEdge(to: point) else { return nil }
        var axis = CruthVec3()
        let status = cruth_retopo_slide_loop_begin(retopo, edge.a, edge.b, &axis)
        guard status == CRUTH_OK else {
            flash(status)
            return nil
        }
        refreshRetopo()
        return SIMD3(axis.x, axis.y, axis.z)
    }

    /// t is absolute from where the loop was at begin; the core clamps it.
    func updateSlideLoop(_ t: Float) {
        guard let retopo, !isBusy else { return }
        cruth_retopo_slide_loop_update(retopo, t)
        refreshRetopo()
    }

    func endSlideLoop() {
        guard let retopo else { return }
        cruth_retopo_slide_loop_end(retopo)
        refreshRetopo()
    }

    /// Cuts a new loop halfway across the quad ring through the edge nearest to point.
    func insertLoop(near point: SIMD3<Float>) {
        guard let retopo, !isBusy, let edge = nearestEdge(to: point) else { return }
        var loop: UInt32 = 0
        let status = cruth_retopo_insert_loop(retopo, edge.a, edge.b, 0.5, &loop)
        if status == CRUTH_OK { flash("Loop of \(loop) vertices added") } else { flash(status) }
        refreshRetopo()
    }

    /// The cage vertex nearest to point within radius (object-space units).
    func nearestCageVertex(to point: SIMD3<Float>, within radius: Float) -> (index: UInt32, position: SIMD3<Float>)? {
        guard let retopo else { return nil }
        var index: UInt32 = 0
        var position = CruthVec3()
        guard cruth_retopo_nearest_vertex(retopo, CruthVec3(x: point.x, y: point.y, z: point.z), radius,
                                          &index, &position) else { return nil }
        return (index, SIMD3(position.x, position.y, position.z))
    }

    /// Tweak (PRD T-03): starts dragging a cage vertex. The whole drag, and the
    /// weld on drop, is one cage undo step.
    func beginTweak(vertex: UInt32) -> Bool {
        guard let retopo, !isBusy else { return false }
        let status = cruth_retopo_tweak_begin(retopo, vertex)
        if status != CRUTH_OK { flash(status) }
        return status == CRUTH_OK
    }

    /// Moves the tweaked vertex to the surface point nearest point.
    func updateTweak(_ point: SIMD3<Float>) {
        guard let retopo, !isBusy else { return }
        cruth_retopo_tweak_update(retopo, CruthVec3(x: point.x, y: point.y, z: point.z))
        refreshRetopo()
    }

    /// Where the dragged vertex would weld if dropped now, if anywhere.
    func tweakCandidate(within radius: Float) -> SIMD3<Float>? {
        guard let retopo else { return nil }
        var position = CruthVec3()
        guard cruth_retopo_tweak_candidate(retopo, radius, &position) else { return nil }
        return SIMD3(position.x, position.y, position.z)
    }

    /// Drops the vertex, welding it onto another within mergeRadius.
    func endTweak(mergeRadius: Float) {
        guard let retopo else { return }
        var merged = false
        let status = cruth_retopo_tweak_end(retopo, mergeRadius, &merged)
        if status != CRUTH_OK { flash(status) } else if merged { flash("Vertices welded") }
        refreshRetopo()
    }

    /// A drag that turned into navigation: put the vertex back.
    func cancelTweak() {
        guard let retopo else { return }
        cruth_retopo_tweak_cancel(retopo)
        refreshRetopo()
    }

    /// Delete (PRD T-03): removes the cage face nearest to point, within radius.
    func deleteFace(near point: SIMD3<Float>, within radius: Float) {
        guard let retopo, !isBusy else { return }
        let status = cruth_retopo_delete_face_near(retopo, CruthVec3(x: point.x, y: point.y, z: point.z), radius)
        if status != CRUTH_OK { flash(retopoStats.quads + retopoStats.triangles + retopoStats.ngons == 0
                                          ? "Draw some of the cage first." : "Tap on a cage face") }
        refreshRetopo()
    }

    private func nearestEdge(to point: SIMD3<Float>) -> (a: UInt32, b: UInt32)? {
        guard let retopo else { return nil }
        var a: UInt32 = 0, b: UInt32 = 0
        guard cruth_retopo_nearest_edge(retopo, CruthVec3(x: point.x, y: point.y, z: point.z), &a, &b) else {
            flash("Draw some of the cage first.")
            return nil
        }
        return (a, b)
    }

    func clearGuides() {
        guideStrokes.removeAll()
        markDirty()
    }

    func relaxRetopo() {
        guard let retopo, !isBusy else { return }
        cruth_retopo_relax(retopo, 3)
        refreshRetopo()
    }

    /// Replaces the sculpt with the retopology, carrying the sculpt over as
    /// multires detail when Keep Sculpt Detail is on (PRD T-06).
    func applyRetopo() {
        guard let retopo, !isBusy else { return }
        guard retopoStats.quads + retopoStats.triangles + retopoStats.ngons > 0 else {
            message = "Draw contours or strips first."
            return
        }
        // A slide or tweak still under a finger (Apply tapped with a second finger)
        // would keep moving the cage while Apply copies it; finish it first.
        cruth_retopo_slide_loop_end(retopo)
        _ = cruth_retopo_tweak_end(retopo, 0, nil)
        liftQuadPen()
        let levels: Int32 = keepDetail ? 2 : 0
        runInBackground("Applying retopology…", command: "Apply retopo, \(levels) detail levels",
                        done: "Retopology applied") { doc in
            cruth_retopo_apply(retopo, doc, levels)
        } then: {
            self.cancelRetopo()
            self.mode = .sculpt
        }
    }

    func cancelRetopo() {
        guard !isBusy else { return }  // Apply may still be reading the cage off the main thread
        if let retopo {
            cruth_retopo_destroy(retopo)
            markDirty()  // the autosave must drop the cage too
        }
        retopo = nil
        retopoEdges = []
        retopoStats = CruthRetopoStats()
        retopoCanUndo = false
        retopoCanRedo = false
        quadPenPending = []
        retopoMirrorEdges = []
        retopoPoles = []
        retopoNonQuads = []
        if mode == .retopo { mode = .sculpt }
    }

    /// Re-reads the cage for the overlay. Every cage edit ends here, so it also
    /// marks the session for autosave unless `edited` is false.
    private func refreshRetopo(edited: Bool = true) {
        guard let retopo else { return }
        if edited { markDirty() }
        retopoStats = cruth_retopo_stats(retopo)
        retopoCanUndo = cruth_retopo_can_undo(retopo)
        retopoCanRedo = cruth_retopo_can_redo(retopo)
        let pending = cruth_retopo_quad_pen_pending(retopo, nil, 0)
        var corners = [CruthVec3](repeating: CruthVec3(), count: pending)
        corners.withUnsafeMutableBufferPointer { buffer in
            _ = cruth_retopo_quad_pen_pending(retopo, buffer.baseAddress, buffer.count)
        }
        quadPenPending = corners.map { SIMD3($0.x, $0.y, $0.z) }
        let count = cruth_retopo_copy_edges(retopo, nil, 0)
        var floats = [Float](repeating: 0, count: count * 6)
        floats.withUnsafeMutableBufferPointer { buffer in
            _ = cruth_retopo_copy_edges(retopo, buffer.baseAddress, buffer.count)
        }
        retopoEdges = stride(from: 0, to: floats.count, by: 3).map {
            SIMD3(floats[$0], floats[$0 + 1], floats[$0 + 2])
        }
        let mirrored = cruth_retopo_copy_mirror_edges(retopo, nil, 0)
        var mirrorFloats = [Float](repeating: 0, count: mirrored * 6)
        mirrorFloats.withUnsafeMutableBufferPointer { buffer in
            _ = cruth_retopo_copy_mirror_edges(retopo, buffer.baseAddress, buffer.count)
        }
        retopoMirrorEdges = stride(from: 0, to: mirrorFloats.count, by: 3).map {
            SIMD3(mirrorFloats[$0], mirrorFloats[$0 + 1], mirrorFloats[$0 + 2])
        }
        retopoPoles = Self.copyPoints(retopo, cruth_retopo_copy_poles)
        retopoNonQuads = Self.copyPoints(retopo, cruth_retopo_copy_non_quads)
    }

    /// Calls a count-then-copy point query twice: once for the count, once to fill.
    private static func copyPoints(_ retopo: OpaquePointer,
                                   _ copy: (OpaquePointer?, UnsafeMutablePointer<CruthVec3>?, Int) -> Int) -> [SIMD3<Float>] {
        var points = [CruthVec3](repeating: CruthVec3(), count: copy(retopo, nil, 0))
        points.withUnsafeMutableBufferPointer { buffer in _ = copy(retopo, buffer.baseAddress, buffer.count) }
        return points.map { SIMD3($0.x, $0.y, $0.z) }
    }

    // MARK: Documents

    /// Starts over on a fresh shape and deletes the autosave.
    func newSculpt(_ shape: StartShape) {
        guard !isBusy else { return }
        Log.session.info("New sculpt: \(shape.title)")
        if mode == .retopo { cancelRetopo() }
        guideStrokes.removeAll()  // they described the old surface
        if inStroke { endStroke() }
        autosaveTimer?.cancel()
        autosaveTimer = nil
        // A write still queued would bring the deleted autosave back.
        waitForAutosave()
        autosaveStore.clear()
        if shape == .cube { loadCube() } else { loadDefaultSphere() }
        dirty = false
        dirtySince = nil
        savePending = false
        confirmRestore(because: "New Sculpt")
        message = nil
    }

    private func loadDefaultSphere() {
        var doc: OpaquePointer?
        let status = cruth_document_create_sphere(5, 1.0, &doc)
        replace(with: doc, status: status)
    }

    /// 40 x 40 quads per side: about the sphere's density over a similar size.
    private func loadCube() {
        var doc: OpaquePointer?
        let status = cruth_document_create_cube(40, 2.0, &doc)
        replace(with: doc, status: status)
    }

    /// Opens the last session's autosave in place of the default sphere.
    private func restoreAutosave() -> Bool {
        guard autosaveStore.exists else { return false }
        Log.autosave.info("Restore started")
        let start = Date()
        guard let restored = autosaveStore.load() else {
            announce("The last session could not be restored and was set aside")
            return false
        }
        lockBaseLevel = cruth_document_base_locked(restored.document)
        replace(with: restored.document, status: CRUTH_OK)
        if let project = restored.project {
            adoptExtras(of: project)
            cruth_project_destroy(project)
        }
        restorePending = true
        Log.autosave.info("Restore ended in \(Self.elapsed(since: start)): \(vertexCount) vertices, \(triangleCount) triangles, " +
                          "level \(level) of \(levelCount - 1), \(guideStrokes.count) guides, cage: \(retopo != nil)")
        announce(restored.project != nil ? Self.restoredMessage : Self.restoredLegacyMessage)
        return true
    }

    /// Takes a loaded project's guide strokes and, when it has one, its
    /// retopology cage. A cage only exists while Retopo mode is open (leaving the
    /// mode discards it), so a saved cage means the user was in Retopo mode:
    /// it reopens there, where it was left.
    private func adoptExtras(of project: OpaquePointer) {
        let points = cruth_project_guide_point_count(project)
        let strokes = Int(cruth_project_guide_stroke_count(project))
        var flat = [CruthVec3](repeating: CruthVec3(), count: points)
        var sizes = [UInt32](repeating: 0, count: strokes)
        let status = flat.withUnsafeMutableBufferPointer { pts in
            sizes.withUnsafeMutableBufferPointer { counts in
                cruth_project_copy_guides(project, pts.baseAddress, pts.count, counts.baseAddress, counts.count)
            }
        }
        var guides: [[SIMD3<Float>]] = []
        if status == CRUTH_OK {
            var at = 0
            for size in sizes {
                guides.append(flat[at..<at + Int(size)].map { SIMD3($0.x, $0.y, $0.z) })
                at += Int(size)
            }
        }
        guideStrokes = guides
        guard cruth_project_has_retopo(project), let document else { return }
        var handle: OpaquePointer?
        guard cruth_project_make_retopo(project, document, &handle) == CRUTH_OK, let handle else {
            Log.autosave.error("The saved retopology cage could not be reopened: \(String(cString: cruth_last_error()))")
            return
        }
        mirrorX = cruth_retopo_mirror_x(handle)  // before the handle is set, so the cage keeps its tolerance
        retopo = handle
        refreshRetopo(edited: false)
        if !quadPenPending.isEmpty { retopoTool = .quadPen }  // taps were waiting: the quad pen was in use
        mode = .retopo
    }

    /// True from a restore until its marker is removed (see AutosaveStore.restoreMarker).
    private var restorePending = false
    /// The GPU has finished a frame of the restored mesh.
    private var restoredFrameCompleted = false
    /// The renderer reports the first completed frame while this is true.
    var restoreAwaitingFrame: Bool { restorePending && !restoredFrameCompleted }

    /// Called by the renderer when a frame of the restored mesh has completed.
    func restoredFrameDrawn() {
        guard restoreAwaitingFrame else { return }
        restoredFrameCompleted = true
        // A couple of seconds more covers whatever follows the first frame of a dense mesh.
        DispatchQueue.main.asyncAfter(deadline: .now() + AutosaveStore.restoreConfirmDelay) { [weak self] in
            self?.confirmRestore(because: "the restored mesh was drawn")
        }
    }

    /// Removes the restore marker, so the next launch restores normally.
    private func confirmRestore(because reason: String) {
        guard restorePending else { return }
        restorePending = false
        autosaveStore.confirmRestore(because: reason)
    }

    /// Leaving the foreground must not leave the marker behind: a background kill
    /// is ordinary and would set a good autosave aside on the next launch.
    private func confirmRestoreOnLeaving(_ phase: ScenePhase) {
        guard restorePending else { return }
        if restoredFrameCompleted {
            confirmRestore(because: "the app left the foreground after drawing it")
        } else if phase == .background {
            // Nothing drawn yet, so a crash cannot have come from drawing it; keep the work.
            confirmRestore(because: "the app went to the background before drawing it")
        }
    }

    /// Shows a status message and reads it out with VoiceOver. At launch the
    /// announcement waits a moment, since VoiceOver drops one made before the UI exists.
    private func announce(_ text: String) {
        message = text
        DispatchQueue.main.asyncAfter(deadline: .now() + 1) {
            UIAccessibility.post(notification: .announcement, argument: text)
        }
    }

    /// The autosave is a project (see AutosaveStore): everything but the undo history comes back.
    static let restoredMessage = "Restored your last session; undo history starts fresh"
    /// An older build's autosave held the current level's mesh only.
    static let restoredLegacyMessage =
        "Restored your last session (saved by an older Cruth): current level only; undo history starts fresh"

    func open(url: URL) {
        guard !isBusy else { return }
        let scoped = url.startAccessingSecurityScopedResource()
        defer { if scoped { url.stopAccessingSecurityScopedResource() } }
        // File names can be personal, so the log gets the type and size only.
        let size = (try? FileManager.default.attributesOfItem(atPath: url.path(percentEncoded: false)))?[.size] as? Int ?? 0
        Log.commands.info("Import .\(url.pathExtension.lowercased()), \(size) bytes, started")
        let start = Date()
        var doc: OpaquePointer?
        let status = cruth_document_load(url.path(percentEncoded: false), &doc)
        replace(with: doc, status: status)
        if status == CRUTH_OK {
            markDirty()
            message = "Opened \(url.lastPathComponent)"
            Log.commands.info("Import ended in \(Self.elapsed(since: start)): \(vertexCount) vertices, \(triangleCount) triangles")
        }
    }

    /// Serialises the current mesh through the core's exporter.
    func exportData(_ format: MeshFileFormat) -> Data? {
        guard let document, !isBusy else { return nil }
        let url = FileManager.default.temporaryDirectory
            .appendingPathComponent("cruth-export-\(UUID().uuidString).\(format.rawValue)")
        defer { try? FileManager.default.removeItem(at: url) }
        Log.commands.info("Export \(format.rawValue.uppercased()) started")
        let start = Date()
        let status = cruth_document_save(document, url.path(percentEncoded: false))
        guard status == CRUTH_OK else {
            report(status, "Export \(format.rawValue.uppercased())")
            return nil
        }
        let data = try? Data(contentsOf: url)
        Log.commands.info("Export ended in \(Self.elapsed(since: start)): \(data?.count ?? 0) bytes")
        return data
    }

    /// Decimates the most detailed level, unwraps it and bakes normal, AO and
    /// height maps from the sculpt into a new folder, off the main thread.
    func exportGameAsset(textureSize: Int32, completion: @escaping (URL) -> Void) {
        guard let document, !isBusy else { return }
        // As exportBakedAsset: the exporter stages its copy at tmp/<folder name> and refuses
        // when one is already there, so the source sits one level down and the old copy goes first.
        let name = "Cruth Asset \(textureSize)px"
        let staging = FileManager.default.temporaryDirectory.appendingPathComponent("Game Asset Export")
        let folder = staging.appendingPathComponent(name)
        try? FileManager.default.removeItem(at: staging)
        try? FileManager.default.removeItem(at: FileManager.default.temporaryDirectory.appendingPathComponent(name))
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        } catch {
            message = error.localizedDescription
            return
        }
        isBusy = true
        busyLabel = "Baking \(textureSize) px maps…"
        let path = folder.path(percentEncoded: false)
        Log.commands.info("Export game asset \(textureSize) px started")
        let start = Date()
        DispatchQueue.global(qos: .userInitiated).async {
            var report = CruthAssetReport()
            let status = cruth_document_export_game_asset(document, path, "cruth", 20_000, textureSize, &report)
            let detail = String(cString: cruth_last_error())
            DispatchQueue.main.async {
                self.isBusy = false
                if status == CRUTH_OK {
                    self.message = "Baked \(report.triangles) triangles, \(report.charts) UV charts"
                    Log.commands.info("Export game asset ended in \(Self.elapsed(since: start)): " +
                                      "\(report.triangles) triangles, \(report.charts) charts, \(report.misses) misses")
                    completion(folder)
                } else {
                    let summary = String(cString: cruth_status_string(status))
                    self.message = detail.isEmpty ? summary : "\(summary): \(detail)"
                    Log.commands.error("Export game asset failed after \(Self.elapsed(since: start)): \(summary): \(detail)")
                }
                self.autosaveIfPending()
            }
        }
    }

    private func replace(with doc: OpaquePointer?, status: CruthStatus) {
        guard status == CRUTH_OK, let doc else {
            report(status, "Load document")
            return
        }
        if mode == .uv { mode = .sculpt }  // the new document has no seams, UVs or bake to show
        resetUVStage()
        if let document { cruth_document_destroy(document) }
        document = doc
        cruth_document_set_base_locked(doc, lockBaseLevel)
        documentGeneration += 1
        refresh()
    }

    // MARK: Strokes

    var coreBrush: CruthBrush {
        var b = cruth_brush_default(brush.core)
        b.radius = radius
        b.strength = strength
        b.invert = invert
        b.pressure_affects_radius = pressureSize
        b.symmetry = (symmetryX ? UInt32(CRUTH_SYMMETRY_X) : 0) | (symmetryY ? UInt32(CRUTH_SYMMETRY_Y) : 0)
            | (symmetryZ ? UInt32(CRUTH_SYMMETRY_Z) : 0)
        b.radial_count = Int32(radialCount)
        b.radial_axis = Int32(radialAxis.rawValue)
        b.falloff = falloff.core
        return b
    }

    func beginStroke() {
        guard let document, !isBusy, !inStroke else { return }
        var b = coreBrush
        strokeFailureLogged = false
        let status = cruth_stroke_begin(document, &b)
        inStroke = status == CRUTH_OK
        logStrokeFailure(status, "begin")
    }

    func addSample(_ position: SIMD3<Float>, pressure: Float) {
        guard let document, inStroke, !isBusy else { return }
        var sample = CruthStrokeSample(position: CruthVec3(x: position.x, y: position.y, z: position.z),
                                       pressure: pressure)
        logStrokeFailure(cruth_stroke_add_sample(document, &sample), "sample")
    }

    /// Ends the stroke beginStroke opened, if any; otherwise does nothing.
    func endStroke() {
        guard let document, inStroke else { return }
        inStroke = false
        logStrokeFailure(cruth_stroke_end(document), "end")
        refresh()
        markDirty()
        autosaveIfPending()
    }

    private func logStrokeFailure(_ status: CruthStatus, _ step: String) {
        guard status != CRUTH_OK, !strokeFailureLogged else { return }
        strokeFailureLogged = true
        Log.input.error("Stroke \(step) failed: \(String(cString: cruth_status_string(status))): " +
                        String(cString: cruth_last_error()))
    }

    func raycast(origin: SIMD3<Float>, direction: SIMD3<Float>) -> (position: SIMD3<Float>, normal: SIMD3<Float>)? {
        guard let document, !isBusy else { return nil }
        var hit = CruthRayHit()
        let found = cruth_document_raycast(document,
                                           CruthVec3(x: origin.x, y: origin.y, z: origin.z),
                                           CruthVec3(x: direction.x, y: direction.y, z: direction.z),
                                           &hit)
        guard found else { return nil }
        return (SIMD3(hit.position.x, hit.position.y, hit.position.z),
                SIMD3(hit.normal.x, hit.normal.y, hit.normal.z))
    }

    /// Pencil Pro squeeze: hold-free toggle into Smooth and back.
    func toggleSmooth() {
        if let previous = brushBeforeSqueeze {
            brush = previous
            brushBeforeSqueeze = nil
        } else {
            brushBeforeSqueeze = brush
            brush = .smooth
        }
    }

    // MARK: Commands

    /// Steps the cage history while a retopology is open (it is separate from the
    /// document's), otherwise the document's.
    func undo() {
        guard !isBusy else { return }
        if inStroke { endStroke() }
        if mode == .uv { return uvUndo(redo: false) }
        if let retopo {
            if cruth_retopo_undo(retopo) { refreshRetopo() }
            return
        }
        guard let document else { return }
        guard cruth_undo(document) else { return }
        Log.input.info("Undo")
        refresh()
        markDirty()
    }

    func redo() {
        guard !isBusy else { return }
        if inStroke { endStroke() }
        if mode == .uv { return uvUndo(redo: true) }
        if let retopo {
            if cruth_retopo_redo(retopo) { refreshRetopo() }
            return
        }
        guard let document else { return }
        guard cruth_redo(document) else { return }
        Log.input.info("Redo")
        refresh()
        markDirty()
    }

    /// Adds a multires level on top of the stack and moves to it (PRD S-01).
    func subdivide() {
        guard let document, !isBusy else { return }
        if cruth_document_vertex_count(document) > 2_000_000 {
            message = "Mesh is already dense; subdividing again would exceed the phase-0 budget."
            return
        }
        runInBackground("Subdividing…", command: "Subdivide") { cruth_document_subdivide($0, 1) }
    }

    func stepLevel(by delta: Int) {
        guard let document, !isBusy else { return }
        let target = Int32(level + delta)
        guard target >= 0, target < Int32(levelCount) else { return }
        if inStroke { endStroke() }
        Log.input.info("Level \(level) -> \(target)")
        run(cruth_document_set_level(document, target), "Set level")
    }

    /// Rebuilds the mesh as an even, closed quad surface (PRD S-02). Drops multires levels.
    func voxelRemesh(resolution: Int32) {
        runInBackground("Voxel remeshing at \(resolution)…", command: "Voxel remesh \(resolution)",
                        done: "Remeshed at \(resolution) voxels") {
            cruth_document_voxel_remesh($0, resolution)
        }
    }

    /// Field-aligned all-quad remesh of the most detailed level (PRD R-01), steered by
    /// any guide strokes (R-02). With Keep Sculpt Detail the sculpt is reprojected as
    /// two multires levels on the new topology (R-04).
    func quadRemesh(faces: UInt64) {
        let guides = guideStrokes
        let levels: Int32 = keepDetail ? 2 : 0
        runInBackground("Quad remeshing to \(faces) faces…", command: "Quad remesh \(faces), \(guides.count) guides",
                        done: "Quad remeshed") { doc in
            let points = guides.flatMap { $0 }.map { CruthVec3(x: $0.x, y: $0.y, z: $0.z) }
            let sizes = guides.map { UInt32($0.count) }
            return points.withUnsafeBufferPointer { pts in
                sizes.withUnsafeBufferPointer { counts in
                    var options = CruthQuadRemeshOptions()
                    options.target_faces = faces
                    options.preserve_sharp = false
                    options.detail_levels = levels
                    options.guide_points = pts.baseAddress
                    options.guide_stroke_sizes = counts.baseAddress
                    options.guide_stroke_count = UInt32(counts.count)
                    return cruth_document_quad_remesh_ex(doc, &options)
                }
            }
        } then: {
            self.guideStrokes.removeAll()  // they described the old surface
        }
    }

    /// Reduces the triangle count by a fraction (PRD S-04). Drops multires levels.
    func decimate(keeping fraction: Double) {
        guard let document, !isBusy else { return }
        let target = max(4, UInt64(Double(cruth_document_triangle_count(document)) * fraction))
        runInBackground("Decimating…", command: "Decimate to \(target)") { cruth_document_decimate($0, target) }
    }

    /// Runs a long document command off the main thread. While it runs, input,
    /// other commands, picking and drawing are suspended, so nothing else
    /// touches the document.
    /// `command` names it in the diagnostics log.
    /// `dirties` is false for commands that leave the autosaved mesh as it was.
    func runInBackground(_ label: String, command: String, done: String? = nil, dirties: Bool = true,
                         _ work: @escaping (OpaquePointer) -> CruthStatus,
                         then: (() -> Void)? = nil) {
        guard let document, !isBusy else { return }
        if inStroke { endStroke() }
        isBusy = true
        busyLabel = label
        Log.commands.info("\(command) started on \(vertexCount) vertices, \(triangleCount) triangles")
        let start = Date()
        DispatchQueue.global(qos: .userInitiated).async {
            let status = work(document)
            let detail = String(cString: cruth_last_error())
            DispatchQueue.main.async {
                self.isBusy = false
                if status == CRUTH_OK {
                    self.message = done
                    self.refresh()
                    if dirties { self.markDirty() }
                    Log.commands.info("\(command) ended in \(Self.elapsed(since: start)): " +
                                      "\(self.vertexCount) vertices, \(self.triangleCount) triangles")
                    then?()
                } else {
                    let summary = String(cString: cruth_status_string(status))
                    self.message = detail.isEmpty ? summary : "\(summary): \(detail)"
                    Log.commands.error("\(command) failed after \(Self.elapsed(since: start)): \(summary): \(detail)")
                }
                self.autosaveIfPending()
            }
        }
    }

    private func run(_ status: CruthStatus, _ what: String) {
        if status == CRUTH_OK {
            message = nil
            refresh()
            markDirty()
        } else {
            report(status, what)
        }
    }

    func clearMask() {
        guard let document, !isBusy else { return }
        cruth_mask_clear(document)
        refresh()
        markDirty()  // projects keep the mask
    }

    func invertMask() {
        guard let document, !isBusy else { return }
        cruth_mask_invert(document)
        refresh()
        markDirty()
    }

    func printReport() -> CruthPrintReport? {
        guard let document, !isBusy else { return nil }
        var result = CruthPrintReport()
        let status = cruth_document_check_print(document, &result)
        guard status == CRUTH_OK else {
            report(status, "Print check")
            return nil
        }
        return result
    }

    func repairForPrint() -> CruthRepairLog? {
        guard let document, !isBusy else { return nil }
        var log = CruthRepairLog()
        Log.commands.info("Repair for print started")
        let start = Date()
        let status = cruth_document_repair_print(document, &log)
        guard status == CRUTH_OK else {
            report(status, "Repair for print")
            return nil
        }
        Log.commands.info("Repair for print ended in \(Self.elapsed(since: start))")
        refresh()
        markDirty()
        return log
    }

    // MARK: Helpers

    func bounds() -> (center: SIMD3<Float>, radius: Float) {
        var lo = CruthVec3(), hi = CruthVec3()
        cruth_document_bounds(document, &lo, &hi)
        let a = SIMD3(lo.x, lo.y, lo.z), b = SIMD3(hi.x, hi.y, hi.z)
        return ((a + b) / 2, simd_length(b - a) / 2)
    }

    func refresh() {
        guard let document else { return }
        canUndo = cruth_can_undo(document)
        canRedo = cruth_can_redo(document)
        vertexCount = cruth_document_vertex_count(document)
        triangleCount = cruth_document_triangle_count(document)
        level = Int(cruth_document_level(document))
        levelCount = Int(cruth_document_level_count(document))
        refreshUV()
    }

    /// Shows a failed C API call in the status bar and logs it; `what` names the call for the log.
    func report(_ status: CruthStatus, _ what: String) {
        let detail = String(cString: cruth_last_error())
        let summary = String(cString: cruth_status_string(status))
        Log.commands.error("\(what) failed: \(summary): \(detail)")
        message = detail.isEmpty ? summary.capitalized : "\(summary.capitalized): \(detail)"
    }

    /// Reports a rejected cage edit for a few seconds; the reason is usually enough.
    private func flash(_ status: CruthStatus) {
        let detail = String(cString: cruth_last_error())
        Log.input.error("Retopo \(retopoTool.title) refused: \(String(cString: cruth_status_string(status))): \(detail)")
        flash(detail.isEmpty ? String(cString: cruth_status_string(status)).capitalized : detail)
    }

    static func elapsed(since start: Date) -> String {
        String(format: "%.3f s", Date().timeIntervalSince(start))
    }

    // MARK: Diagnostics

    func scenePhaseChanged(to phase: ScenePhase) {
        Log.session.info("Scene phase \(String(describing: phase))")
        // iPadOS may end a background app at any time; save before that can happen.
        if phase != .active {
            confirmRestoreOnLeaving(phase)
            autosave(reason: "scene \(String(describing: phase))")
        }
    }

    // MARK: Autosave

    /// Edit-driven saves are debounced: one runs once edits pause for the quiet delay...
    private static let autosaveQuietDelay: TimeInterval = AutosaveStore.delayOverride ?? 3
    /// ...but no later than this after the first unsaved edit, so non-stop work is saved too...
    private static let autosaveMaxDelay: TimeInterval = (AutosaveStore.delayOverride ?? 30) * 2
    /// ...and never sooner than this after the previous save started.
    private static let autosaveMinInterval: TimeInterval = AutosaveStore.delayOverride ?? 30

    private let autosaveStore = AutosaveStore.standard()
    /// Writes run here, off the main thread. They write a capture of the session
    /// taken on the main thread (cruth_project_capture: it shares the multires
    /// stack with the undo history instead of copying it), never the document
    /// itself, so edits never wait for a write. A capture is never taken during
    /// a stroke or a background command, so it never holds half an edit.
    private let autosaveQueue = DispatchQueue(label: "org.cruth.autosave", qos: .utility)
    private var isSaving = false
    /// The document changed since the last autosave snapshot.
    private var dirty = false
    /// When the oldest unsaved edit was made.
    private var dirtySince: Date?
    /// A save fell due during a stroke, command or other save; it runs when that ends.
    private var savePending = false
    /// Keeps the app running in the background while a pending save waits for a command.
    private var pendingSaveTask: BackgroundTask?
    private var inStroke = false
    private var lastSaveStart = Date.distantPast
    private var autosaveTimer: DispatchWorkItem?

    func markDirty() {
        dirty = true
        if dirtySince == nil { dirtySince = Date() }
        scheduleAutosave()
    }

    /// (Re)starts the debounce timer.
    private func scheduleAutosave() {
        autosaveTimer?.cancel()
        let now = Date()
        let due = max(min(now.addingTimeInterval(Self.autosaveQuietDelay),
                          (dirtySince ?? now).addingTimeInterval(Self.autosaveMaxDelay)),
                      lastSaveStart.addingTimeInterval(Self.autosaveMinInterval))
        let item = DispatchWorkItem { [weak self] in
            self?.autosaveTimer = nil
            self?.autosave(reason: "edits")
        }
        autosaveTimer = item
        DispatchQueue.main.asyncAfter(deadline: .now() + max(0, due.timeIntervalSince(now)), execute: item)
    }

    private func autosaveIfPending() {
        if savePending { autosave(reason: "deferred") }
    }

    /// Saves the document if it changed since the last save: a snapshot on the
    /// main thread, the write on the autosave queue.
    func autosave(reason: String) {
        guard dirty, let document else { return }
        if isBusy || inStroke || isSaving {
            if !savePending {
                let why = isBusy ? "a command is running" : inStroke ? "a stroke is in progress" : "a save is running"
                Log.autosave.info("Autosave (\(reason)) deferred: \(why)")
            }
            savePending = true
            // Leaving the foreground during a command: stay alive until the save can run.
            if pendingSaveTask == nil, UIApplication.shared.applicationState != .active {
                pendingSaveTask = BackgroundTask(name: "Autosave pending")
            }
            return
        }
        autosaveTimer?.cancel()
        autosaveTimer = nil
        let snapshotStart = Date()
        let snapshot = captureProject(document)
        let status: CruthStatus = snapshot != nil ? CRUTH_OK : snapshotStatus
        let snapshotTime = Self.elapsed(since: snapshotStart)
        let task = BackgroundTask(name: "Autosave")
        pendingSaveTask?.end()
        pendingSaveTask = nil
        guard status == CRUTH_OK, let snapshot else {
            Log.autosave.error("Autosave (\(reason)) snapshot failed: \(String(cString: cruth_status_string(status))): " +
                               String(cString: cruth_last_error()))
            savePending = false
            lastSaveStart = snapshotStart  // e.g. out of memory: don't retry every few seconds
            scheduleAutosave()  // dirty stays set: try again later
            task.end()
            return
        }
        isSaving = true
        dirty = false
        dirtySince = nil
        savePending = false
        lastSaveStart = snapshotStart
        let generation = documentGeneration
        let store = autosaveStore
        let vertices = vertexCount
        autosaveQueue.async {
            let start = Date()
            let result = Result { try store.write(snapshot) }
            cruth_project_destroy(snapshot)
            let seconds = String(format: "%.3f s", Date().timeIntervalSince(start))
            DispatchQueue.main.async {
                self.isSaving = false
                switch result {
                case .success(let bytes):
                    // The file on disk is no longer the one being restored.
                    self.confirmRestore(because: "a newer autosave was written")
                    Log.autosave.info("Autosave (\(reason)): snapshot \(snapshotTime) on the main thread, " +
                                      "write \(seconds): \(vertices) vertices, \(bytes) bytes")
                case .failure(let error):
                    Log.autosave.error("Autosave (\(reason)) failed after \(seconds): \(error)")
                    if generation == self.documentGeneration, !self.dirty {
                        self.dirty = true
                        self.dirtySince = Date()
                    }
                }
                task.end()
                if self.savePending { self.autosave(reason: "deferred") } else if self.dirty { self.scheduleAutosave() }
            }
        }
    }

    /// Status of the last failed captureProject.
    private var snapshotStatus = CRUTH_OK

    /// Captures the document, the guide strokes and the cage (when Retopo is
    /// open) for a project file. Cheap: see cruth_project_capture.
    private func captureProject(_ document: OpaquePointer) -> OpaquePointer? {
        let points = guideStrokes.flatMap { $0 }.map { CruthVec3(x: $0.x, y: $0.y, z: $0.z) }
        let sizes = guideStrokes.map { UInt32($0.count) }
        var project: OpaquePointer?
        snapshotStatus = points.withUnsafeBufferPointer { pts in
            sizes.withUnsafeBufferPointer { counts in
                cruth_project_capture(document, pts.baseAddress, counts.baseAddress, UInt32(counts.count), retopo, &project)
            }
        }
        return snapshotStatus == CRUTH_OK ? project : nil
    }

    // MARK: Project files

    /// Writes the session as a .cruth file in the temp folder off the main
    /// thread (the capture is cheap; the write is not), then hands the file to
    /// `completion` for the system file exporter.
    func saveProject(completion: @escaping (URL) -> Void) {
        guard let document, !isBusy else { return }
        if inStroke { endStroke() }
        let start = Date()
        guard let project = captureProject(document) else {
            report(snapshotStatus, "Save project")
            return
        }
        Log.commands.info("Save project started: capture \(Self.elapsed(since: start)) on the main thread")
        let folder = FileManager.default.temporaryDirectory.appendingPathComponent("Save \(UUID().uuidString)")
        let url = folder.appendingPathComponent("Cruth Sculpt.cruth")
        isBusy = true
        busyLabel = "Saving project…"
        DispatchQueue.global(qos: .userInitiated).async {
            var status = CRUTH_ERROR_IO
            if (try? FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)) != nil {
                status = cruth_project_save(project, url.path(percentEncoded: false))
            }
            cruth_project_destroy(project)
            let detail = String(cString: cruth_last_error())
            DispatchQueue.main.async {
                self.isBusy = false
                if status == CRUTH_OK {
                    let bytes = (try? FileManager.default.attributesOfItem(atPath: url.path))?[.size] as? Int ?? 0
                    Log.commands.info("Save project ended in \(Self.elapsed(since: start)): \(bytes) bytes")
                    completion(url)
                } else {
                    let summary = String(cString: cruth_status_string(status))
                    self.message = detail.isEmpty ? summary : "\(summary): \(detail)"
                    Log.commands.error("Save project failed: \(summary): \(detail)")
                }
                self.autosaveIfPending()
            }
        }
    }

    /// Replaces the session with a .cruth project: every level and the level it
    /// was saved at, mask, seams and UVs, guides, and a cage (reopening Retopo).
    /// Loads off the main thread; the caller asks the user first.
    func openProject(url: URL) {
        guard !isBusy else { return }
        if inStroke { endStroke() }
        let start = Date()
        isBusy = true
        busyLabel = "Opening project…"
        DispatchQueue.global(qos: .userInitiated).async {
            let scoped = url.startAccessingSecurityScopedResource()
            // File names can be personal, so the log gets the size only.
            let size = (try? FileManager.default.attributesOfItem(atPath: url.path(percentEncoded: false)))?[.size] as? Int ?? 0
            var loaded: OpaquePointer?
            var made: OpaquePointer?
            var result = cruth_project_load(url.path(percentEncoded: false), &loaded)
            if scoped { url.stopAccessingSecurityScopedResource() }
            if result == CRUTH_OK, let loaded { result = cruth_project_make_document(loaded, &made) }
            let detail = String(cString: cruth_last_error())
            let project = loaded, doc = made, status = result
            DispatchQueue.main.async {
                self.isBusy = false
                defer { if let project { cruth_project_destroy(project) } }
                guard status == CRUTH_OK, let doc, let project else {
                    let summary = String(cString: cruth_status_string(status))
                    self.message = detail.isEmpty ? summary.capitalized : "\(summary.capitalized): \(detail)"
                    Log.commands.error("Open project (\(size) bytes) failed: \(summary): \(detail)")
                    return
                }
                if self.mode == .retopo { self.cancelRetopo() }
                self.lockBaseLevel = cruth_document_base_locked(doc)
                self.replace(with: doc, status: CRUTH_OK)
                self.guideStrokes = []
                self.adoptExtras(of: project)
                self.markDirty()  // the autosave follows the opened project
                self.message = "Opened \(url.deletingPathExtension().lastPathComponent)"
                Log.commands.info("Open project ended in \(Self.elapsed(since: start)): \(self.vertexCount) vertices, " +
                                  "level \(self.level) of \(self.levelCount - 1), \(self.guideStrokes.count) guides")
                self.autosaveIfPending()
            }
        }
    }

    /// Blocks until queued autosave writes have finished. Only New Sculpt needs
    /// it, so a late write cannot bring back the autosave it deletes.
    private func waitForAutosave() {
        guard isSaving else { return }
        let start = Date()
        autosaveQueue.sync {}
        Log.autosave.info("New Sculpt waited \(Self.elapsed(since: start)) for an autosave write")
    }

    /// The plain-text summary that Share Diagnostics puts next to the log files.
    func diagnosticsSummary() -> String {
        """
        Cruth \(Diagnostics.appVersion), core \(String(cString: cruth_version()))
        \(Diagnostics.systemVersion)
        Device: \(Diagnostics.deviceModel)
        Date: \(Date().formatted(.iso8601))
        Mesh: \(vertexCount) vertices, \(triangleCount) triangles, level \(level) of \(levelCount - 1)
        Mode: \(mode.title)\(mode == .retopo ? ", tool \(retopoTool.title)" : ""), brush \(brush.title), \
        finger sculpting \(fingerSculpting ? "on" : "off")
        Busy: \(isBusy ? busyLabel : "no")

        """
    }

    /// Each flash gets a token, so a repeat of the same message gets its own 4 s
    /// rather than being cleared early by the earlier one's timer.
    private var flashToken = 0

    func flash(_ text: String) {
        message = text
        flashToken += 1
        let token = flashToken
        DispatchQueue.main.asyncAfter(deadline: .now() + 4) { [weak self] in
            guard let self, self.flashToken == token, self.message == text else { return }
            self.message = nil
        }
    }
}
