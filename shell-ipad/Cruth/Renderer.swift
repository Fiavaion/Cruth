import Accelerate
import MetalKit
import simd

/// Draws the session's mesh in the chosen shading mode, with an optional
/// wireframe of its polygon edges on top. Vertex data is re-copied from the
/// core only when its geometry revision changes, into one of three buffers so
/// the CPU never writes a buffer the GPU is still reading.
///
/// In UV mode the base mesh can instead draw de-indexed from its UV corners,
/// with a UV checker or with the baked normal and AO maps.
final class Renderer: NSObject, MTKViewDelegate {
    private struct Uniforms {
        var viewProjection: float4x4
        var view: float4x4
    }

    private static let floatsPerVertex = 7
    private static let framesInFlight = 3

    let session: SculptSession
    var camera = OrbitCamera()

    private let device: MTLDevice
    private let queue: MTLCommandQueue
    private let shadingPipelines: [ShadingMode: MTLRenderPipelineState]
    private let wirePipeline: MTLRenderPipelineState
    private let depthState: MTLDepthStencilState
    /// X-ray surfaces and the wire over them: no occlusion, no depth writes.
    private let unoccludedState: MTLDepthStencilState
    /// The wire over a solid mode: tested against the surface, never written.
    private let wireDepthState: MTLDepthStencilState
    private let inFlight = DispatchSemaphore(value: Renderer.framesInFlight)

    private var vertexBuffers: [MTLBuffer?] = Array(repeating: nil, count: Renderer.framesInFlight)
    private var vertexRevisions: [UInt64] = Array(repeating: .max, count: Renderer.framesInFlight)
    private var indexBuffer: MTLBuffer?
    private var indexCount = 0
    /// Index buffers follow (document generation, topology revision): a new
    /// document starts its revisions again from zero.
    private struct TopologyKey: Equatable {
        var generation: Int
        var revision: UInt64
    }
    private var topologyKey: TopologyKey?
    private var edgeBuffer: MTLBuffer?
    private var edgeIndexCount = 0
    private var edgeKey: TopologyKey?
    private var framedGeneration = -1
    private var frameIndex = 0

    // UV mode surfaces. The corner buffer is replaced, never rewritten, when the
    // UVs or the geometry change, so a frame in flight keeps the one it drew from.
    private let checkerPipeline: MTLRenderPipelineState
    private let bakedPipeline: MTLRenderPipelineState
    private let mapSampler: MTLSamplerState
    private let whiteTexture: MTLTexture
    private struct CornerKey: Equatable {
        var uv: UVIdentity
        var geometry: UInt64
    }
    private var cornerBuffer: MTLBuffer?
    private var cornerCount = 0
    private var cornerKey: CornerKey?
    private var bakedMaps: (serial: Int, tiles: Int, normal: MTLTexture?, ao: MTLTexture?)?
    fileprivate struct BakedFlags {
        var hasNormal: UInt32
        var hasAO: UInt32
        var tiles: UInt32
    }
    /// Preview slices are at most this size: 4 tiles of 4096 px at full size would
    /// take about 450 MB of GPU memory next to the sculpt. Export stays full size.
    private static let maxPreviewSize = 2048

    init?(view: MTKView, session: SculptSession) {
        guard let device = view.device,
              let queue = device.makeCommandQueue(),
              let library = device.makeDefaultLibrary() else { return nil }

        func makePipeline(_ label: String, vertex: String, fragment: String,
                          blended: Bool) -> MTLRenderPipelineState? {
            let descriptor = MTLRenderPipelineDescriptor()
            descriptor.label = label
            descriptor.vertexFunction = library.makeFunction(name: vertex)
            descriptor.fragmentFunction = library.makeFunction(name: fragment)
            descriptor.colorAttachments[0].pixelFormat = view.colorPixelFormat
            descriptor.depthAttachmentPixelFormat = view.depthStencilPixelFormat
            if blended {
                let color = descriptor.colorAttachments[0]!
                color.isBlendingEnabled = true
                color.sourceRGBBlendFactor = .sourceAlpha
                color.destinationRGBBlendFactor = .oneMinusSourceAlpha
                color.sourceAlphaBlendFactor = .one
                color.destinationAlphaBlendFactor = .oneMinusSourceAlpha
            }
            return try? device.makeRenderPipelineState(descriptor: descriptor)
        }
        func makeDepthState(_ compare: MTLCompareFunction, write: Bool) -> MTLDepthStencilState? {
            let depth = MTLDepthStencilDescriptor()
            depth.depthCompareFunction = compare
            depth.isDepthWriteEnabled = write
            return device.makeDepthStencilState(descriptor: depth)
        }

        var shadingPipelines: [ShadingMode: MTLRenderPipelineState] = [:]
        for mode in ShadingMode.allCases {
            guard let pipeline = makePipeline(mode.title, vertex: "sculpt_vertex", fragment: mode.fragmentFunction,
                                              blended: mode == .xray) else { return nil }
            shadingPipelines[mode] = pipeline
        }
        guard let wirePipeline = makePipeline("Wireframe", vertex: "wire_vertex", fragment: "wire_fragment",
                                              blended: true),
              let depthState = makeDepthState(.less, write: true),
              let unoccludedState = makeDepthState(.always, write: false),
              let wireDepthState = makeDepthState(.lessEqual, write: false),
              let checkerPipeline = makePipeline("UV checker", vertex: "uv_vertex", fragment: "checker_fragment",
                                                 blended: false),
              let bakedPipeline = makePipeline("Baked preview", vertex: "uv_vertex", fragment: "baked_fragment",
                                               blended: false) else { return nil }

        // Mipmaps reach two levels down only: the bake dilates a few texels past
        // each chart, and coarser levels would blend in the background.
        let sampler = MTLSamplerDescriptor()
        sampler.minFilter = .linear
        sampler.magFilter = .linear
        sampler.mipFilter = .linear
        sampler.lodMaxClamp = 2
        sampler.sAddressMode = .clampToEdge
        sampler.tAddressMode = .clampToEdge
        // A one-slice array, so it binds where a map array is expected.
        let white = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: .rgba8Unorm, width: 1, height: 1,
                                                             mipmapped: false)
        white.textureType = .type2DArray
        white.arrayLength = 1
        guard let mapSampler = device.makeSamplerState(descriptor: sampler),
              let whiteTexture = device.makeTexture(descriptor: white) else { return nil }
        let texel: [UInt8] = [255, 255, 255, 255]
        whiteTexture.replace(region: MTLRegionMake2D(0, 0, 1, 1), mipmapLevel: 0, slice: 0, withBytes: texel,
                             bytesPerRow: 4, bytesPerImage: 4)
        self.checkerPipeline = checkerPipeline
        self.bakedPipeline = bakedPipeline
        self.mapSampler = mapSampler
        self.whiteTexture = whiteTexture

        self.device = device
        self.queue = queue
        self.shadingPipelines = shadingPipelines
        self.wirePipeline = wirePipeline
        self.depthState = depthState
        self.unoccludedState = unoccludedState
        self.wireDepthState = wireDepthState
        self.session = session
        super.init()
        let size = view.drawableSize
        camera.aspect = Float(size.width / max(size.height, 1))
    }

    func mtkView(_ view: MTKView, drawableSizeWillChange size: CGSize) {
        camera.aspect = Float(size.width / max(size.height, 1))
    }

    func draw(in view: MTKView) {
        // A background command may be rewriting the mesh; keep the last frame.
        guard let document = session.document, !session.isBusy else { return }
        if framedGeneration != session.documentGeneration {
            framedGeneration = session.documentGeneration
            let b = session.bounds()
            camera.frame(center: b.center, radius: b.radius)
            view.setNeedsLayout()  // the overlay was laid out for the old camera
        }

        inFlight.wait()
        let slot = frameIndex % Renderer.framesInFlight
        frameIndex += 1
        let key = TopologyKey(generation: session.documentGeneration,
                              revision: cruth_document_topology_revision(document))
        let shading = session.shading
        // Seams are painted along the base edges, so UV mode always shows them.
        let uvMode = session.mode == .uv
        let wireframe = session.wireframe || uvMode
        syncTopology(document, key: key)
        if wireframe { syncEdges(document, key: key) }
        syncVertices(document, slot: slot)
        let surface = uvMode ? uvSurfaceDraw(document) : nil

        guard indexCount > 0,
              let vertexBuffer = vertexBuffers[slot],
              let indexBuffer,
              let pass = view.currentRenderPassDescriptor,
              let drawable = view.currentDrawable,
              let commands = queue.makeCommandBuffer(),
              let encoder = commands.makeRenderCommandEncoder(descriptor: pass) else {
            inFlight.signal()
            return
        }
        let semaphore = inFlight
        commands.addCompletedHandler { _ in semaphore.signal() }

        var uniforms = Uniforms(viewProjection: camera.viewProjection, view: camera.viewMatrix)
        let drawWire = wireframe && edgeIndexCount > 0 && edgeBuffer != nil
        // The UV surfaces are opaque whatever the shading mode.
        let xray = shading == .xray && surface == nil
        encoder.setRenderPipelineState(surface?.pipeline ?? shadingPipelines[shading]!)
        encoder.setDepthStencilState(xray ? unoccludedState : depthState)
        // Pushes the surface back a little so the wire, which lies exactly on
        // it, wins the depth test instead of z-fighting.
        if drawWire && !xray { encoder.setDepthBias(2, slopeScale: 2, clamp: 0) }
        encoder.setFrontFacing(.counterClockwise)
        encoder.setCullMode(.none)
        encoder.setVertexBytes(&uniforms, length: MemoryLayout<Uniforms>.stride, index: 1)
        if let surface {
            encoder.setVertexBuffer(surface.corners, offset: 0, index: 0)
            var flags = surface.flags
            encoder.setFragmentBytes(&flags, length: MemoryLayout<BakedFlags>.stride, index: 0)
            encoder.setFragmentTexture(surface.normal, index: 0)
            encoder.setFragmentTexture(surface.ao, index: 1)
            encoder.setFragmentSamplerState(mapSampler, index: 0)
            encoder.drawPrimitives(type: .triangle, vertexStart: 0, vertexCount: surface.count)
        } else {
            encoder.setVertexBuffer(vertexBuffer, offset: 0, index: 0)
            encoder.drawIndexedPrimitives(type: .triangle, indexCount: indexCount, indexType: .uint32,
                                          indexBuffer: indexBuffer, indexBufferOffset: 0)
        }
        if drawWire, let edgeBuffer {
            // Dark lines read on clay and on the mask tint; in X-ray every edge
            // shows, so they are light and faint enough to stack.
            var color: SIMD4<Float> = xray ? SIMD4(0.9, 0.95, 1.0, 0.18) : SIMD4(0.04, 0.05, 0.07, 0.55)
            encoder.setDepthBias(0, slopeScale: 0, clamp: 0)
            encoder.setRenderPipelineState(wirePipeline)
            encoder.setDepthStencilState(xray ? unoccludedState : wireDepthState)
            encoder.setVertexBuffer(vertexBuffer, offset: 0, index: 0)
            encoder.setFragmentBytes(&color, length: MemoryLayout<SIMD4<Float>>.stride, index: 0)
            encoder.drawIndexedPrimitives(type: .line, indexCount: edgeIndexCount, indexType: .uint32,
                                          indexBuffer: edgeBuffer, indexBufferOffset: 0)
        }
        encoder.endEncoding()
        if session.restoreAwaitingFrame {
            // A restore counts once the GPU has drawn the restored mesh (see AutosaveStore.restoreMarker).
            let session = self.session
            commands.addCompletedHandler { _ in DispatchQueue.main.async { session.restoredFrameDrawn() } }
        }
        commands.present(drawable)
        commands.commit()
    }

    private func syncTopology(_ document: OpaquePointer, key: TopologyKey) {
        guard key != topologyKey else { return }
        let count = cruth_document_triangle_count(document) * 3
        guard count > 0,
              let buffer = device.makeBuffer(length: count * MemoryLayout<UInt32>.stride, options: .storageModeShared)
        else {
            indexCount = 0
            return
        }
        let pointer = buffer.contents().bindMemory(to: UInt32.self, capacity: count)
        guard cruth_document_copy_triangles(document, pointer, count) == CRUTH_OK else {
            indexCount = 0
            return
        }
        indexBuffer = buffer
        indexCount = count
        topologyKey = key
        // Vertex count may have changed too: force every slot to re-copy.
        vertexRevisions = Array(repeating: .max, count: Renderer.framesInFlight)
    }

    /// Polygon edges for the wireframe, fetched only while it is shown. A failed
    /// upload leaves the key unset, so the next frame tries again.
    private func syncEdges(_ document: OpaquePointer, key: TopologyKey) {
        guard key != edgeKey else { return }
        edgeIndexCount = 0
        let count = cruth_document_edge_count(document) * 2
        guard count > 0,
              let buffer = device.makeBuffer(length: count * MemoryLayout<UInt32>.stride, options: .storageModeShared)
        else { return }
        let pointer = buffer.contents().bindMemory(to: UInt32.self, capacity: count)
        guard cruth_document_copy_edges(document, pointer, count) == CRUTH_OK else { return }
        edgeBuffer = buffer
        edgeIndexCount = count
        edgeKey = key
    }

    private func syncVertices(_ document: OpaquePointer, slot: Int) {
        let revision = cruth_document_geometry_revision(document)
        guard revision != vertexRevisions[slot] else { return }
        let floats = cruth_document_vertex_count(document) * Renderer.floatsPerVertex
        let bytes = floats * MemoryLayout<Float>.stride
        if (vertexBuffers[slot]?.length ?? 0) < bytes {
            vertexBuffers[slot] = device.makeBuffer(length: max(bytes, 16), options: .storageModeShared)
        }
        guard let buffer = vertexBuffers[slot] else { return }
        let pointer = buffer.contents().bindMemory(to: Float.self, capacity: floats)
        if cruth_document_copy_vertices(document, pointer, floats) == CRUTH_OK {
            vertexRevisions[slot] = revision
        }
    }
}

// MARK: UV mode surfaces

private extension Renderer {
    /// What a UV checker or baked preview draw needs.
    struct SurfaceDraw {
        var pipeline: MTLRenderPipelineState
        var corners: MTLBuffer
        var count: Int
        var normal: MTLTexture
        var ao: MTLTexture
        var flags: BakedFlags
    }

    /// The chosen UV surface, or nil for the plain mesh (also while the UVs or
    /// the bake it needs are missing).
    func uvSurfaceDraw(_ document: OpaquePointer) -> SurfaceDraw? {
        let surface = session.uvSurface
        guard surface != .plain, syncCorners(document), let corners = cornerBuffer else { return nil }
        if surface == .checker {
            return SurfaceDraw(pipeline: checkerPipeline, corners: corners, count: cornerCount, normal: whiteTexture,
                               ao: whiteTexture, flags: BakedFlags(hasNormal: 0, hasAO: 0, tiles: 1))
        }
        syncBakedMaps()
        guard let maps = bakedMaps, maps.normal != nil || maps.ao != nil else { return nil }
        return SurfaceDraw(pipeline: bakedPipeline, corners: corners, count: cornerCount,
                           normal: maps.normal ?? whiteTexture, ao: maps.ao ?? whiteTexture,
                           flags: BakedFlags(hasNormal: maps.normal != nil ? 1 : 0, hasAO: maps.ao != nil ? 1 : 0,
                                             tiles: UInt32(maps.tiles)))
    }

    /// Level 0's UV corners (CRUTH_UV_CORNER_FLOATS each), re-copied when the
    /// UVs or the geometry change. A failed copy leaves the key unset, so the next
    /// frame tries again.
    func syncCorners(_ document: OpaquePointer) -> Bool {
        guard let identity = session.uvIdentity else { return false }
        let key = CornerKey(uv: identity, geometry: cruth_document_geometry_revision(document))
        guard key != cornerKey else { return cornerCount > 0 }
        cornerKey = nil
        cornerCount = 0
        let count = cruth_uv_corner_count(document)
        let floats = count * Int(CRUTH_UV_CORNER_FLOATS)
        guard count > 0,
              let buffer = device.makeBuffer(length: floats * MemoryLayout<Float>.stride, options: .storageModeShared)
        else { return false }
        let pointer = buffer.contents().bindMemory(to: Float.self, capacity: floats)
        guard cruth_uv_copy_corners(document, pointer, floats) == CRUTH_OK else { return false }
        cornerBuffer = buffer
        cornerCount = count
        cornerKey = key
        return true
    }

    /// Uploads the session's bake once per bake, one array slice per UDIM tile:
    /// the normal map as linear RGBA8 (it holds vectors, not colours, so no sRGB
    /// decode), AO as R8. Slices above maxPreviewSize are scaled down first.
    /// Rows arrive top-down with v = 1 at the top, Metal's texture origin, so the
    /// shader samples tile floor(u) at (u - tile, 1 - v).
    ///
    /// Worst case (4 tiles baked at 4096, both maps): 2048 px slices with mips,
    /// 4 x 21.3 MB normal + 4 x 5.3 MB AO = about 107 MB of GPU memory, plus a
    /// 64 MB full-size staging buffer that is freed once the upload is done.
    func syncBakedMaps() {
        guard let bake = session.bake, let report = session.bakeReport else {
            bakedMaps = nil
            return
        }
        guard bakedMaps?.serial != session.bakeSerial else { return }
        let size = Int(report.texture_size)
        let side = min(size, Renderer.maxPreviewSize)
        let tiles = max(Int(report.tiles), 1)
        // A bake of other maps only (height, curvature, cavity) has nothing to preview or stage.
        guard report.maps & UInt32(CRUTH_BAKE_MAP_NORMAL | CRUTH_BAKE_MAP_AO) != 0 else {
            bakedMaps = (session.bakeSerial, tiles, nil, nil)
            return
        }
        var full = [UInt8](repeating: 0, count: size * size * 4)
        var scaled = [UInt8](repeating: 0, count: side == size ? 0 : side * side * 4)
        var grey = [UInt8]()
        let commands = queue.makeCommandBuffer()
        let blit = commands?.makeBlitCommandEncoder()
        func upload(_ bit: Int, _ format: MTLPixelFormat) -> MTLTexture? {
            guard report.maps & UInt32(bit) != 0 else { return nil }
            let descriptor = MTLTextureDescriptor.texture2DDescriptor(pixelFormat: format, width: side,
                                                                      height: side, mipmapped: true)
            descriptor.textureType = .type2DArray
            descriptor.arrayLength = tiles
            descriptor.usage = .shaderRead
            guard let texture = device.makeTexture(descriptor: descriptor) else { return nil }
            for tile in 0..<tiles {
                let status = full.withUnsafeMutableBufferPointer {
                    cruth_bake_copy_rgba8(bake, UInt32(bit), Int32(tile), $0.baseAddress, $0.count)
                }
                if status != CRUTH_OK {
                    // The bake has no image for this tile (nothing covered it): a neutral slice,
                    // a flat normal or open AO, so the other tiles still show.
                    var neutral: [UInt8] = format == .r8Unorm ? [255, 255, 255, 255] : [128, 128, 255, 255]
                    full.withUnsafeMutableBytes { memset_pattern4($0.baseAddress!, &neutral, $0.count) }
                }
                if side != size, !Self.scale(full, size, into: &scaled, side) { return nil }
                let rgba = side == size ? full : scaled
                let region = MTLRegionMake2D(0, 0, side, side)
                if format == .r8Unorm {
                    if grey.count != side * side { grey = [UInt8](repeating: 0, count: side * side) }
                    guard Self.redChannel(rgba, side, into: &grey) else { return nil }
                    texture.replace(region: region, mipmapLevel: 0, slice: tile, withBytes: grey, bytesPerRow: side,
                                    bytesPerImage: side * side)
                } else {
                    texture.replace(region: region, mipmapLevel: 0, slice: tile, withBytes: rgba,
                                    bytesPerRow: side * 4, bytesPerImage: side * side * 4)
                }
            }
            blit?.generateMipmaps(for: texture)
            return texture
        }
        let normal = upload(Int(CRUTH_BAKE_MAP_NORMAL), .rgba8Unorm)
        let ao = upload(Int(CRUTH_BAKE_MAP_AO), .r8Unorm)
        blit?.endEncoding()
        commands?.commit()
        bakedMaps = (session.bakeSerial, tiles, normal, ao)
    }

    /// Resamples a square RGBA8 image (vImage, so a 4096 px tile takes milliseconds).
    static func scale(_ source: [UInt8], _ size: Int, into target: inout [UInt8], _ side: Int) -> Bool {
        source.withUnsafeBytes { from in
            target.withUnsafeMutableBytes { to in
                // vImage only reads the source.
                var src = vImage_Buffer(data: UnsafeMutableRawPointer(mutating: from.baseAddress),
                                        height: vImagePixelCount(size),
                                        width: vImagePixelCount(size), rowBytes: size * 4)
                var dst = vImage_Buffer(data: to.baseAddress, height: vImagePixelCount(side),
                                        width: vImagePixelCount(side), rowBytes: side * 4)
                return vImageScale_ARGB8888(&src, &dst, nil, vImage_Flags(kvImageNoFlags)) == kvImageNoError
            }
        }
    }

    /// The first channel of a square RGBA8 image (AO is grey, so red is the value).
    static func redChannel(_ source: [UInt8], _ side: Int, into target: inout [UInt8]) -> Bool {
        source.withUnsafeBytes { from in
            target.withUnsafeMutableBytes { to in
                var src = vImage_Buffer(data: UnsafeMutableRawPointer(mutating: from.baseAddress),
                                        height: vImagePixelCount(side),
                                        width: vImagePixelCount(side), rowBytes: side * 4)
                var dst = vImage_Buffer(data: to.baseAddress, height: vImagePixelCount(side),
                                        width: vImagePixelCount(side), rowBytes: side)
                return vImageExtractChannel_ARGB8888(&src, &dst, 0, vImage_Flags(kvImageNoFlags)) == kvImageNoError
            }
        }
    }
}

private extension ShadingMode {
    /// One pipeline per mode, so no fragment branches on the mode.
    var fragmentFunction: String {
        switch self {
        case .lit: return "sculpt_fragment"
        case .flat: return "flat_fragment"
        case .xray: return "xray_fragment"
        case .normals: return "normals_fragment"
        }
    }
}
