// SPDX-License-Identifier: MIT
import CoreGraphics
import CoreText
import Foundation
import simd

/// What UV mode draws on the base mesh: the plain low-poly, a UV checker, or
/// the low-poly with the baked maps.
enum UVSurface: String, CaseIterable, Identifiable {
    case plain, checker, baked
    var id: String { rawValue }
    var title: String { rawValue.capitalized }
}

/// A map the UV panel can bake and show as a picture.
enum BakeMapKind: String, CaseIterable, Identifiable {
    case normal, height, ao, curvature, cavity
    var id: String { rawValue }
    var title: String { self == .ao ? "AO" : rawValue.capitalized }
    /// Its CRUTH_BAKE_MAP_* bit.
    var bit: UInt32 {
        switch self {
        case .normal: return UInt32(CRUTH_BAKE_MAP_NORMAL)
        case .height: return UInt32(CRUTH_BAKE_MAP_HEIGHT)
        case .ao: return UInt32(CRUTH_BAKE_MAP_AO)
        case .curvature: return UInt32(CRUTH_BAKE_MAP_CURVATURE)
        case .cavity: return UInt32(CRUTH_BAKE_MAP_CAVITY)
        }
    }
}

/// Which UVs the document holds. The uv revision also moves on seam edits,
/// level changes and undo, none of which change the UVs themselves, so the
/// layout picture, the renderer's corner buffer and the bake follow this instead
/// (re-read only when the revision moves).
struct UVIdentity: Equatable {
    var generation: Int
    var corners: Int
    var charts: UInt64
    var tiles: Int
    var utilisation: Float
    var stretch: Float
    var density: Float
}

/// The UV layout view's pictures, drawn off the main thread once per set of UVs.
/// UDIM tiles sit in a grid, 1001 at the top left: one tile alone, two side by
/// side, three or four as two rows of two.
struct UVLayout {
    let identity: UVIdentity
    let thumbnail: CGImage
    let image: CGImage
    let segments: Int

    static func grid(tiles: Int) -> (columns: Int, rows: Int) {
        tiles <= 1 ? (1, 1) : (2, (tiles + 1) / 2)
    }
    var grid: (columns: Int, rows: Int) { Self.grid(tiles: identity.tiles) }
    /// Width over height.
    var aspect: CGFloat { CGFloat(grid.columns) / CGFloat(grid.rows) }
}

/// Carries a result out of a background command.
private final class Box<T> {
    var value: T
    init(_ value: T) { self.value = value }
}

/// UV mode (PRD U-01..U-04, K-01, K-02): seams, unwrap and bake on the base level.
///
/// Seams, UVs and picking positions belong to level 0, so UV mode shows level 0
/// and puts the user's level back on leaving. A level change is a document undo
/// step, so the switch is kept out of the way of seam undo: undo in UV mode only
/// steps back while the document stays on level 0, and leaving with nothing
/// recorded undoes the switch instead of adding another level change.
extension SculptSession {
    // MARK: Entering and leaving

    func enterUVMode() {
        guard let document else { return }
        uvEntryLevel = level
        uvStepsSinceEntry = 0
        if level != 0 {
            let status = cruth_document_set_level(document, 0)
            if status != CRUTH_OK {
                report(status, "Show level 0")
                uvEntryLevel = 0
            }
        }
        refresh()
        if uvSurface == .baked, bake == nil { uvSurface = .plain }
        if uvSurface == .checker, uvIdentity == nil { uvSurface = .plain }
        Log.input.info("UV mode from level \(uvEntryLevel)")
    }

    func leaveUVMode() {
        guard let document else { return }
        let target = uvEntryLevel
        uvEntryLevel = 0
        defer { uvStepsSinceEntry = 0 }
        guard target > 0, level == 0, target < levelCount else { return }
        // Nothing recorded since the switch: undoing it leaves the history as it
        // was before UV mode (the switch stays as a redo step).
        if uvStepsSinceEntry == 0, cruth_undo(document), cruth_document_level(document) == Int32(target) {
            refresh()
            markDirty()  // an autosave taken in UV mode stored level 0 as the current level
            return
        }
        let status = cruth_document_set_level(document, Int32(target))
        if status != CRUTH_OK { report(status, "Restore level \(target)") }
        refresh()
        markDirty()
    }

    /// Undo and redo in UV mode: a step that would leave level 0 (the switch into
    /// UV mode, or an older level change) is put straight back.
    func uvUndo(redo: Bool) {
        guard let document else { return }
        let refusal = "Earlier steps are on another level: leave UV mode to \(redo ? "redo" : "undo") them."
        if !redo, uvEntryLevel > 0, uvStepsSinceEntry == 0 {
            flash(refusal)
            return
        }
        guard redo ? cruth_redo(document) : cruth_undo(document) else { return }
        if cruth_document_level(document) != 0 {
            _ = redo ? cruth_undo(document) : cruth_redo(document)
            refresh()
            flash(refusal)
            return
        }
        uvStepsSinceEntry += redo ? 1 : -1
        Log.input.info(redo ? "Redo" : "Undo")
        refresh()
        markDirty()  // projects keep seams and UVs, which this step changed
    }

    // MARK: Seams

    /// A finished stroke on the model in UV mode: a tap marks or erases the
    /// nearest edge, a drag paints or erases along the edges under it.
    func seamPath(_ points: [SIMD3<Float>], isTap: Bool) {
        guard let document, !isBusy, let first = points.first else { return }
        var edit = CruthSeamEdit()
        let status: CruthStatus
        if isTap {
            status = cruth_seam_tap(document, CruthVec3(x: first.x, y: first.y, z: first.z), seamErase, &edit)
        } else {
            let stroke = points.map { CruthVec3(x: $0.x, y: $0.y, z: $0.z) }
            status = stroke.withUnsafeBufferPointer {
                cruth_seam_paint(document, $0.baseAddress, UInt32($0.count), seamErase, &edit)
            }
        }
        guard status == CRUTH_OK else {
            report(status, isTap ? "Seam tap" : "Seam stroke")
            return
        }
        if edit.edges_changed > 0 {
            uvStepsSinceEntry += 1
            markDirty()  // projects keep seams
        }
        Log.input.info("Seam \(isTap ? "tap" : "stroke") \(seamErase ? "erased" : "added") \(edit.edges_changed) edges, " +
                       "\(edit.segments_skipped) gaps")
        refresh()
        if edit.segments_skipped > 0 {
            let gaps = edit.segments_skipped == 1 ? "1 gap" : "\(edit.segments_skipped) gaps"
            flash("Part of the stroke found no edge path (\(gaps) skipped). Draw closer along the edges.")
        } else if edit.edges_changed == 0 {
            flash(seamErase ? "No seam there to erase" : "Those edges are already seams")
        }
    }

    func clearSeams() {
        guard let document, !isBusy, seamCount > 0 else { return }
        let status = cruth_seam_clear(document)
        guard status == CRUTH_OK else { return report(status, "Clear seams") }
        uvStepsSinceEntry += 1
        markDirty()
        Log.input.info("Clear seams")
        refresh()
    }

    // MARK: Unwrap

    /// Unwraps level 0 into the chosen number of UDIM tiles, along the painted seams.
    func unwrap() {
        guard document != nil, !isBusy else { return }
        let tiles = Int32(uvTiles)
        runInBackground("Unwrapping…", command: "Unwrap, \(seamCount) seams, \(tiles) tiles") { doc in
            var options = cruth_unwrap_options_default()
            options.tiles = tiles
            return cruth_document_unwrap(doc, &options, nil)
        } then: {
            self.uvStepsSinceEntry += 1
            guard let stats = self.unwrapStats else { return }
            // The core never uses more tiles than there are charts.
            if stats.tiles < tiles {
                self.flash("Only \(stats.charts) \(stats.charts == 1 ? "chart" : "charts"), so \(stats.tiles) " +
                           "\(stats.tiles == 1 ? "tile" : "tiles") used: paint seams for more charts")
            } else {
                self.flash(stats.tiles > 1 ? "Unwrapped into \(stats.charts) charts on \(stats.tiles) tiles"
                                           : "Unwrapped into \(stats.charts) charts")
            }
        }
    }

    // MARK: Bake

    var bakeMapBits: UInt32 {
        (bakeNormal ? BakeMapKind.normal.bit : 0) | (bakeHeight ? BakeMapKind.height.bit : 0)
            | (bakeAO ? BakeMapKind.ao.bit : 0) | (bakeCurvature ? BakeMapKind.curvature.bit : 0)
            | (bakeCavity ? BakeMapKind.cavity.bit : 0)
    }

    /// Bakes the most detailed level onto level 0. The old bake goes first, so
    /// nothing can draw or export it while the new one is made.
    func bakeMaps() {
        guard document != nil, !isBusy else { return }
        guard uvIdentity != nil else { return flash("Unwrap first: the bake needs UVs.") }
        let maps = bakeMapBits
        guard maps != 0 else { return flash("Pick at least one map to bake.") }
        dropBake()
        let size = Int32(bakeSize)
        let result = Box<OpaquePointer?>(nil)
        runInBackground("Baking \(size) px maps…", command: "Bake \(size) px, maps \(maps)", dirties: false) { doc in
            var options = cruth_bake_options_default()
            options.texture_size = size
            options.maps = maps
            options.use_gpu = true  // occlusion rays on the GPU when it can; the core falls back to the CPU
            var handle: OpaquePointer?
            let status = cruth_document_bake(doc, &options, &handle)
            result.value = handle
            return status
        } then: {
            guard let handle = result.value else { return }
            self.bake = handle
            self.bakeIdentity = self.uvIdentity
            let report = cruth_bake_report(handle)
            self.bakeReport = report
            self.bakeSerial += 1
            Log.commands.info("Bake: \(report.texels) texels, \(report.misses) misses, self bake \(report.self_bake), " +
                              "stale \(report.uv_stale), occlusion on GPU \(report.ao_on_gpu)")
            self.flash(report.self_bake ? "Baked, but there was no detail to capture" : "Baked \(report.texture_size) px maps")
        }
    }

    /// The maps the current bake holds, in the panel's order.
    var bakedMapKinds: [BakeMapKind] {
        guard let maps = bakeReport?.maps else { return [] }
        return BakeMapKind.allCases.filter { maps & $0.bit != 0 }
    }

    /// One baked map and tile as a picture for the maps viewer, at most 2048 px a
    /// side. Main thread, never while a command runs: a bake is read from one thread
    /// at a time. The bytes are shown as stored, so a normal map has its usual colours.
    func bakedMapImage(_ kind: BakeMapKind, tile: Int) -> CGImage? {
        guard let bake, !isBusy, let baked = bakeReport, baked.maps & kind.bit != 0,
              tile >= 0, tile < Int(baked.tiles) else { return nil }
        let size = Int(baked.texture_size)
        var bytes = [UInt8](repeating: 0, count: size * size * 4)
        let status = bytes.withUnsafeMutableBufferPointer {
            cruth_bake_copy_rgba8(bake, kind.bit, Int32(tile), $0.baseAddress, $0.count)
        }
        guard status == CRUTH_OK else {
            report(status, "Show the \(kind.title) map")
            return nil
        }
        guard let space = CGColorSpace(name: CGColorSpace.sRGB),
              let provider = CGDataProvider(data: Data(bytes) as CFData),
              let full = CGImage(width: size, height: size, bitsPerComponent: 8, bitsPerPixel: 32, bytesPerRow: size * 4,
                                 space: space, bitmapInfo: CGBitmapInfo(rawValue: CGImageAlphaInfo.noneSkipLast.rawValue),
                                 provider: provider, decode: nil, shouldInterpolate: true, intent: .defaultIntent)
        else { return nil }
        let side = min(size, 2048)
        guard side < size else { return full }
        // A 4096 map is 64 MB as a picture: keep a quarter of that on screen.
        guard let context = CGContext(data: nil, width: side, height: side, bitsPerComponent: 8, bytesPerRow: 0,
                                      space: space, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue) else { return full }
        context.interpolationQuality = .high
        context.draw(full, in: CGRect(x: 0, y: 0, width: side, height: side))
        return context.makeImage() ?? full
    }

    /// Frees the bake (main thread, never while a command runs).
    func dropBake() {
        if let bake { cruth_bake_destroy(bake) }
        bake = nil
        bakeIdentity = nil
        bakeReport = nil
        bakeSerial += 1
        if uvSurface == .baked { uvSurface = .plain }
    }

    /// Writes the bake (mesh as baked and its maps) into a new folder off the main
    /// thread and hands the folder on, for the same exporter as Export Game Asset.
    func exportBakedAsset(completion: @escaping (URL) -> Void) {
        guard let bake, !isBusy else { return }
        let size = bakeReport?.texture_size ?? 0
        // The exporter stages its copy at tmp/<folder name> and refuses when something is
        // already there (its own copy from an earlier export, or the source), so the
        // source sits one level down and the old copy goes first.
        let name = "Cruth Baked Asset \(size)px"
        let staging = FileManager.default.temporaryDirectory.appendingPathComponent("Baked Asset Export")
        let folder = staging.appendingPathComponent(name)
        try? FileManager.default.removeItem(at: staging)
        try? FileManager.default.removeItem(at: FileManager.default.temporaryDirectory.appendingPathComponent(name))
        do {
            try FileManager.default.createDirectory(at: folder, withIntermediateDirectories: true)
        } catch {
            message = error.localizedDescription
            return
        }
        let path = folder.path(percentEncoded: false)
        let files = Box<UInt64>(0)
        runInBackground("Writing baked asset…", command: "Export baked asset", dirties: false) { _ in
            var count: UInt64 = 0
            let status = cruth_bake_export(bake, path, "cruth", &count)
            files.value = count
            return status
        } then: {
            self.message = "Wrote \(files.value) files"
            completion(folder)
        }
    }

    // MARK: State

    /// Re-reads seams, UVs and their stats when the uv revision moved; called by refresh().
    func refreshUV() {
        guard let document else { return }
        let revision = cruth_document_uv_revision(document)
        if let seen = uvRevisionSeen, seen.generation == documentGeneration, seen.revision == revision { return }
        uvRevisionSeen = (documentGeneration, revision)

        seamCount = cruth_seam_count(document)
        let count = cruth_seam_copy_segments(document, nil, 0)
        var floats = [Float](repeating: 0, count: count * 6)
        floats.withUnsafeMutableBufferPointer { _ = cruth_seam_copy_segments(document, $0.baseAddress, $0.count) }
        seamSegments = stride(from: 0, to: floats.count, by: 3).map { SIMD3(floats[$0], floats[$0 + 1], floats[$0 + 2]) }
        uvStale = cruth_document_uv_stale(document)

        var identity: UVIdentity?
        if cruth_document_has_uv(document) {
            let stats = cruth_document_unwrap_stats(document)
            unwrapStats = stats
            identity = UVIdentity(generation: documentGeneration, corners: cruth_uv_corner_count(document),
                                  charts: stats.charts, tiles: max(Int(stats.tiles), 1),
                                  utilisation: stats.utilisation, stretch: stats.max_stretch,
                                  density: stats.texels_per_unit)
        } else {
            unwrapStats = nil
        }
        if identity != uvIdentity {
            uvIdentity = identity
            rebuildLayout()
            if uvSurface == .checker, identity == nil { uvSurface = .plain }
        }
        // The bake belongs to the UVs it was made with.
        if bake != nil, bakeIdentity != identity { dropBake() }
    }

    /// Forgets everything UV mode knew about the old document.
    func resetUVStage() {
        dropBake()
        uvRevisionSeen = nil
        uvIdentity = nil
        uvLayout = nil
        uvLayoutSerial += 1
        unwrapStats = nil
        seamCount = 0
        seamSegments = []
        uvStale = false
        uvSurface = .plain
        uvEntryLevel = 0
        uvStepsSinceEntry = 0
    }

    /// Copies the layout edges here (the document's thread) and draws them on a
    /// background queue, so a dense layout never holds up the UI.
    private func rebuildLayout() {
        uvLayoutSerial += 1
        let serial = uvLayoutSerial
        guard let document, let identity = uvIdentity else {
            uvLayout = nil
            return
        }
        let count = cruth_uv_edge_count(document)
        var edges = [Float](repeating: 0, count: count * Int(CRUTH_UV_EDGE_FLOATS))
        let status = edges.withUnsafeMutableBufferPointer { cruth_uv_copy_edges(document, $0.baseAddress, $0.count) }
        guard status == CRUTH_OK else {
            uvLayout = nil
            return report(status, "UV layout")
        }
        let tiles = identity.tiles
        DispatchQueue.global(qos: .userInitiated).async {
            // Thumbnail labels are large for their cell: the thumbnail shows a 2 x 2 grid at 56 pt a tile.
            guard let thumbnail = Self.drawLayout(edges, tiles: tiles, width: 384, interior: 0.6, border: 1.6,
                                                  label: 0.15),
                  let image = Self.drawLayout(edges, tiles: tiles, width: tiles > 1 ? 2048 : 1536, interior: 1,
                                              border: 3, label: 0.06) else { return }
            DispatchQueue.main.async {
                guard self.uvLayoutSerial == serial else { return }
                self.uvLayout = UVLayout(identity: identity, thumbnail: thumbnail, image: image, segments: count)
            }
        }
    }

    /// The UDIM tiles as square cells in UVLayout's grid, `width` pixels across,
    /// v = 1 at the top of each: interior edges thin and muted, chart borders bold
    /// and bright. Tile t holds u in [t, t + 1). With more than one tile, each cell
    /// carries its UDIM number (1001 + t) in the top-left corner, `label` of the
    /// cell high; one tile draws without it.
    private static func drawLayout(_ edges: [Float], tiles: Int, width: Int, interior: CGFloat, border: CGFloat,
                                   label: CGFloat) -> CGImage? {
        let grid = UVLayout.grid(tiles: tiles)
        let cellSide = width / grid.columns
        guard let space = CGColorSpace(name: CGColorSpace.sRGB),
              let context = CGContext(data: nil, width: cellSide * grid.columns, height: cellSide * grid.rows,
                                      bitsPerComponent: 8, bytesPerRow: 0, space: space,
                                      bitmapInfo: CGImageAlphaInfo.premultipliedLast.rawValue)
        else { return nil }
        let cell = CGFloat(cellSide)
        let inset = cell * 0.02
        let scale = cell - 2 * inset
        // An empty grid slot (the fourth, with three tiles) stays darker than a tile.
        context.setFillColor(CGColor(srgbRed: 0.05, green: 0.05, blue: 0.06, alpha: 1))
        context.fill(CGRect(x: 0, y: 0, width: CGFloat(context.width), height: CGFloat(context.height)))

        // CoreGraphics is y-up, so v maps straight onto y and v = 1 lands at the top;
        // grid row 0 is the top row.
        func origin(_ tile: Int) -> CGPoint {
            CGPoint(x: CGFloat(tile % grid.columns) * cell, y: CGFloat(grid.rows - 1 - tile / grid.columns) * cell)
        }
        for tile in 0..<tiles {
            let o = origin(tile)
            context.setFillColor(CGColor(srgbRed: 0.09, green: 0.1, blue: 0.12, alpha: 1))
            context.fill(CGRect(x: o.x, y: o.y, width: cell, height: cell))
            context.setStrokeColor(CGColor(srgbRed: 0.45, green: 0.47, blue: 0.52, alpha: 1))
            context.setLineWidth(max(1, border / 2))
            context.stroke(CGRect(x: o.x + inset, y: o.y + inset, width: scale, height: scale))
        }

        let inner = CGMutablePath(), outer = CGMutablePath()
        let stride = Int(CRUTH_UV_EDGE_FLOATS)
        for i in Swift.stride(from: 0, to: edges.count - stride + 1, by: stride) {
            let path = edges[i + 4] > 0.5 ? outer : inner
            // Charts never span tiles, so an edge's midpoint names its tile.
            let tile = min(max(Int(((edges[i] + edges[i + 2]) * 0.5).rounded(.down)), 0), tiles - 1)
            let o = origin(tile)
            let u0 = CGFloat(edges[i] - Float(tile)), u1 = CGFloat(edges[i + 2] - Float(tile))
            path.move(to: CGPoint(x: o.x + inset + u0 * scale, y: o.y + inset + CGFloat(edges[i + 1]) * scale))
            path.addLine(to: CGPoint(x: o.x + inset + u1 * scale, y: o.y + inset + CGFloat(edges[i + 3]) * scale))
        }
        context.setLineCap(.round)
        context.addPath(inner)
        context.setStrokeColor(CGColor(srgbRed: 0.42, green: 0.62, blue: 0.85, alpha: 0.7))
        context.setLineWidth(interior)
        context.strokePath()
        context.addPath(outer)
        context.setStrokeColor(CGColor(srgbRed: 1, green: 0.85, blue: 0.3, alpha: 1))
        context.setLineWidth(border)
        context.strokePath()

        if tiles > 1 {
            let font = CTFontCreateUIFontForLanguage(.emphasizedSystem, cell * label, nil)
            for tile in 0..<tiles {
                let text = NSAttributedString(string: String(1001 + tile), attributes: [
                    NSAttributedString.Key(kCTFontAttributeName as String): font as Any,
                    NSAttributedString.Key(kCTForegroundColorAttributeName as String):
                        CGColor(srgbRed: 1, green: 1, blue: 1, alpha: 0.95),
                ])
                let line = CTLineCreateWithAttributedString(text)
                // Image bounds are measured from the context's text position, which the
                // previous label's draw moved on: measure every label from the origin.
                context.textPosition = .zero
                let bounds = CTLineGetImageBounds(line, context)
                let o = origin(tile)
                let pad = cell * label * 0.25
                // A dark backdrop keeps the number readable over the charts.
                let backdrop = CGRect(x: o.x + inset, y: o.y + cell - inset - bounds.height - 2 * pad,
                                      width: bounds.width + 2 * pad, height: bounds.height + 2 * pad)
                context.setFillColor(CGColor(srgbRed: 0, green: 0, blue: 0, alpha: 0.6))
                context.addPath(CGPath(roundedRect: backdrop, cornerWidth: pad, cornerHeight: pad, transform: nil))
                context.fillPath()
                context.textPosition = CGPoint(x: backdrop.minX + pad - bounds.minX,
                                               y: backdrop.minY + pad - bounds.minY)
                CTLineDraw(line, context)
            }
        }
        return context.makeImage()
    }
}
