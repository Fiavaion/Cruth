// SPDX-License-Identifier: MIT
// Metal ray-tracing backend for GPU occlusion (cruth/gpu_occlusion.hpp).
// Compiled with ARC. The kernel source is compiled at runtime, so neither
// CMake nor Xcode needs a shader build step for it.
#include "cruth/gpu_occlusion.hpp"

#if defined(CRUTH_HAS_METAL)

#import <Foundation/Foundation.h>
#import <Metal/Metal.h>
#include <TargetConditionals.h>
#if TARGET_OS_IPHONE
#include <os/proc.h>
#endif

#include <algorithm>
#include <cstring>
#include <deque>
#include <string>

namespace cruth {

namespace {

// The sample loop is a port of cpu_open_rays in bake.cpp: keep the two in step.
// Safe math and precise sin/cos keep the directions within rounding of the CPU's.
constexpr const char* kKernelSource = R"msl(
#include <metal_stdlib>
#include <metal_raytracing>
using namespace metal;
using namespace metal::raytracing;

struct Point {
    packed_float3 origin;
    packed_float3 normal;
    uint texel;
};

struct Params {
    uint count;
    int samples;
    float reach;
};

static float hash01(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return float(x) / 4294967296.0f;
}

kernel void occlusion(primitive_acceleration_structure accel [[buffer(0)]],
                      const device Point* points [[buffer(1)]],
                      device ushort* open_out [[buffer(2)]],
                      constant Params& p [[buffer(3)]],
                      uint i [[thread_position_in_grid]]) {
    if (i >= p.count) return;
    const float3 o = float3(points[i].origin);
    const float3 N = float3(points[i].normal);
    const float3 tx = normalize(cross(N, abs(N.x) < 0.9f ? float3(1, 0, 0) : float3(0, 1, 0)));
    const float3 ty = cross(N, tx);
    const int s = p.samples;
    const float rot = hash01(points[i].texel * 2654435761u) * 2.0f * M_PI_F;
    intersector<> isect;
    isect.assume_geometry_type(geometry_type::triangle);
    isect.accept_any_intersection(true);
    uint open = 0;
    for (int k = 0; k < s; ++k) {
        const float r1 = (float(k) + 0.5f) / float(s);
        const float phi = rot + float(k) * 2.399963f;
        const float r = sqrt(r1);
        const float3 dir = tx * (r * precise::cos(phi)) + ty * (r * precise::sin(phi)) + N * sqrt(max(0.0f, 1 - r1));
        const ray rr(o, normalize(dir), 0.0f, p.reach);
        if (isect.intersect(rr, accel).type == intersection_type::none) ++open;
    }
    open_out[i] = ushort(open);
}
)msl";

struct Params {
    std::uint32_t count;
    std::int32_t samples;
    float reach;
};

constexpr std::size_t kMaxChunkPoints = std::size_t(1) << 18;  // 7 MB in, 0.5 MB out per slot
constexpr double kTargetChunkSeconds = 0.1;
constexpr double kFirstChunkRays = double(1 << 22);
constexpr int kSlots = 2;  // command buffers in flight

Error metal_error(const char* what, NSError* error) {
    std::string message = std::string("GPU occlusion: ") + what;
    const char* description = error ? error.localizedDescription.UTF8String : nullptr;
    if (description) message += std::string(": ") + description;
    return Error{ErrorCode::Internal, message};
}

Error exception_error(NSException* exception) {
    const char* reason = exception.reason.UTF8String;  // the reason may be nil
    return Error{ErrorCode::Internal, std::string("GPU occlusion: ") + (reason ? reason : "exception")};
}

// What the build may still allocate. iOS ends an app that goes over its memory
// limit instead of failing the allocation, so the build has to ask first.
constexpr std::uint64_t kMemoryHeadroom = std::uint64_t(256) << 20;  // left for the bake's own images

std::uint64_t available_memory() {
    const std::uint64_t hooked = gpu_occlusion_test_hooks().available_memory;
    if (hooked > 0) return hooked;
#if TARGET_OS_IPHONE
    return os_proc_available_memory();
#else
    return UINT64_MAX;
#endif
}

}  // namespace

struct GpuOcclusion::Impl {
    id<MTLDevice> device;
    id<MTLCommandQueue> queue;
    id<MTLComputePipelineState> pipeline;
    id<MTLAccelerationStructure> accel;
    id<MTLBuffer> points[kSlots];
    id<MTLBuffer> open[kSlots];
    std::size_t capacity = 0;
    double rays_per_second = 0;  // measured on completed chunks; 0 until the first
    int chunks_done = 0;         // for the failure test hook
};

GpuOcclusion::GpuOcclusion(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
GpuOcclusion::~GpuOcclusion() = default;

Result<std::unique_ptr<GpuOcclusion>> GpuOcclusion::create(const TriangleBVH& bvh) {
    @autoreleasepool {
        @try {
            if (bvh.empty()) return Error{ErrorCode::InvalidArgument, "GPU occlusion: no triangles"};
            auto impl = std::make_unique<Impl>();
            impl->device = MTLCreateSystemDefaultDevice();
            if (!impl->device) return Error{ErrorCode::UnsupportedFormat, "GPU occlusion: no Metal device"};
            if (!impl->device.supportsRaytracing) {
                return Error{ErrorCode::UnsupportedFormat, "GPU occlusion: the GPU has no ray tracing"};
            }
            MTLCompileOptions* options = [MTLCompileOptions new];
            options.mathMode = MTLMathModeSafe;
            options.languageVersion = MTLLanguageVersion3_1;
            NSError* error = nil;
            id<MTLLibrary> library = [impl->device newLibraryWithSource:@(kKernelSource) options:options error:&error];
            if (!library) return metal_error("shader compile failed", error);
            id<MTLFunction> function = [library newFunctionWithName:@"occlusion"];
            if (!function) return metal_error("kernel missing", nil);
            impl->pipeline = [impl->device newComputePipelineStateWithFunction:function error:&error];
            if (!impl->pipeline) return metal_error("pipeline creation failed", error);
            impl->queue = [impl->device newCommandQueue];
            if (!impl->queue) return metal_error("no command queue", nil);

            // The BVH's own triangles, so GPU rays see exactly the CPU's geometry.
            const auto& positions = bvh.positions();
            static_assert(sizeof(Vec3) == 3 * sizeof(float));
            const std::size_t triangles = bvh.triangle_count();
            id<MTLBuffer> vertices = [impl->device newBufferWithBytes:positions.data()
                                                               length:positions.size() * sizeof(Vec3)
                                                              options:MTLResourceStorageModeShared];
            id<MTLBuffer> indices = [impl->device newBufferWithLength:triangles * 3 * sizeof(std::uint32_t)
                                                              options:MTLResourceStorageModeShared];
            if (!vertices || !indices) return Error{ErrorCode::OutOfMemory, "GPU occlusion: mesh buffers"};
            auto* ids = static_cast<std::uint32_t*>(indices.contents);
            for (std::size_t t = 0; t < triangles; ++t) {
                const auto& tri = bvh.triangle(Index(t));
                std::memcpy(ids + 3 * t, tri.data(), 3 * sizeof(std::uint32_t));
            }

            MTLAccelerationStructureTriangleGeometryDescriptor* geometry =
                [MTLAccelerationStructureTriangleGeometryDescriptor descriptor];
            geometry.vertexBuffer = vertices;
            geometry.vertexFormat = MTLAttributeFormatFloat3;
            geometry.vertexStride = sizeof(Vec3);
            geometry.indexBuffer = indices;
            geometry.indexType = MTLIndexTypeUInt32;
            geometry.triangleCount = triangles;
            geometry.opaque = YES;
            MTLPrimitiveAccelerationStructureDescriptor* descriptor = [MTLPrimitiveAccelerationStructureDescriptor descriptor];
            descriptor.geometryDescriptors = @[ geometry ];
            const MTLAccelerationStructureSizes sizes = [impl->device accelerationStructureSizesWithDescriptor:descriptor];
            const std::uint64_t needed = std::uint64_t(sizes.accelerationStructureSize) + sizes.buildScratchBufferSize;
            const std::uint64_t available = available_memory();
            if (needed > available || available - needed < kMemoryHeadroom) {
                return Error{ErrorCode::OutOfMemory, "GPU occlusion: not enough free memory for this sculpt"};
            }
            id<MTLAccelerationStructure> built = [impl->device newAccelerationStructureWithSize:sizes.accelerationStructureSize];
            id<MTLBuffer> scratch = [impl->device newBufferWithLength:sizes.buildScratchBufferSize
                                                              options:MTLResourceStorageModePrivate];
            id<MTLBuffer> compacted_size = [impl->device newBufferWithLength:sizeof(std::uint32_t)
                                                                     options:MTLResourceStorageModeShared];
            if (!built || !scratch || !compacted_size) {
                return Error{ErrorCode::OutOfMemory, "GPU occlusion: acceleration structure memory"};
            }
            id<MTLCommandBuffer> build = [impl->queue commandBuffer];
            id<MTLAccelerationStructureCommandEncoder> encoder = [build accelerationStructureCommandEncoder];
            [encoder buildAccelerationStructure:built descriptor:descriptor scratchBuffer:scratch scratchBufferOffset:0];
            [encoder writeCompactedAccelerationStructureSize:built toBuffer:compacted_size offset:0];
            [encoder endEncoding];
            [build commit];
            [build waitUntilCompleted];
            if (build.status != MTLCommandBufferStatusCompleted) {
                return metal_error("acceleration structure build failed", build.error);
            }

            // The structure keeps its own copy of the triangles: free the inputs before compacting.
            scratch = nil;
            geometry.vertexBuffer = nil;
            geometry.indexBuffer = nil;
            vertices = nil;
            indices = nil;
            // Compaction typically halves the structure's memory.
            const std::uint32_t size = *static_cast<const std::uint32_t*>(compacted_size.contents);
            id<MTLAccelerationStructure> compact = size > 0 ? [impl->device newAccelerationStructureWithSize:size] : nil;
            if (compact) {
                id<MTLCommandBuffer> copy = [impl->queue commandBuffer];
                id<MTLAccelerationStructureCommandEncoder> copier = [copy accelerationStructureCommandEncoder];
                [copier copyAndCompactAccelerationStructure:built toAccelerationStructure:compact];
                [copier endEncoding];
                [copy commit];
                [copy waitUntilCompleted];
                impl->accel = copy.status == MTLCommandBufferStatusCompleted ? compact : built;
            } else {
                impl->accel = built;
            }
            return std::unique_ptr<GpuOcclusion>(new GpuOcclusion(std::move(impl)));
        } @catch (NSException* exception) {
            return exception_error(exception);
        }
    }
}

Status GpuOcclusion::trace(std::span<const OcclusionPoint> points, int samples, float reach,
                           std::span<std::uint16_t> open, std::size_t* done) {
    if (done) *done = 0;
    if (open.size() < points.size() || samples < 1 || samples > 65535) {
        return Error{ErrorCode::InvalidArgument, "GPU occlusion: bad trace arguments"};
    }
    Impl& m = *impl_;
    const GpuOcclusionTestHooks hooks = gpu_occlusion_test_hooks();
    const std::size_t limit = hooks.max_chunk_points > 0 ? std::min(hooks.max_chunk_points, kMaxChunkPoints)
                                                         : kMaxChunkPoints;
    @autoreleasepool {
        @try {
            if (m.capacity < limit) {
                for (int s = 0; s < kSlots; ++s) {
                    m.points[s] = [m.device newBufferWithLength:limit * sizeof(OcclusionPoint)
                                                        options:MTLResourceStorageModeShared];
                    m.open[s] = [m.device newBufferWithLength:limit * sizeof(std::uint16_t)
                                                      options:MTLResourceStorageModeShared];
                    if (!m.points[s] || !m.open[s]) {
                        m.capacity = 0;
                        return Error{ErrorCode::OutOfMemory, "GPU occlusion: chunk buffers"};
                    }
                }
                m.capacity = limit;
            }
            const NSUInteger width = m.pipeline.threadExecutionWidth;
            const NSUInteger group = std::max<NSUInteger>(width, std::min<NSUInteger>(m.pipeline.maxTotalThreadsPerThreadgroup,
                                                                                      4 * width));
            struct InFlight {
                id<MTLCommandBuffer> buffer;
                int slot;
                std::size_t begin, count;
            };
            std::deque<InFlight> flight;
            std::size_t next = 0, finished = 0;
            int slot = 0;
            Status failure;
            while (finished < points.size()) {
                // Keep up to kSlots chunks queued; each sized for about kTargetChunkSeconds.
                while (failure.is_ok() && next < points.size() && int(flight.size()) < kSlots) {
                    const double rays = m.rays_per_second > 0 ? m.rays_per_second * kTargetChunkSeconds : kFirstChunkRays;
                    const std::size_t want = std::size_t(std::max(1.0, rays / double(samples)));
                    const std::size_t count = std::min({want, limit, points.size() - next});
                    std::memcpy(m.points[slot].contents, points.data() + next, count * sizeof(OcclusionPoint));
                    const Params params{std::uint32_t(count), samples, reach};
                    id<MTLCommandBuffer> buffer = [m.queue commandBuffer];
                    id<MTLComputeCommandEncoder> encoder = [buffer computeCommandEncoder];
                    if (!buffer || !encoder) {
                        failure = metal_error("could not encode a chunk", nil);
                        break;
                    }
                    [encoder setComputePipelineState:m.pipeline];
                    [encoder setAccelerationStructure:m.accel atBufferIndex:0];
                    [encoder setBuffer:m.points[slot] offset:0 atIndex:1];
                    [encoder setBuffer:m.open[slot] offset:0 atIndex:2];
                    [encoder setBytes:&params length:sizeof(params) atIndex:3];
                    [encoder dispatchThreads:MTLSizeMake(count, 1, 1) threadsPerThreadgroup:MTLSizeMake(group, 1, 1)];
                    [encoder endEncoding];
                    [buffer commit];
                    flight.push_back({buffer, slot, next, count});
                    next += count;
                    slot = (slot + 1) % kSlots;
                }
                if (flight.empty()) break;
                const InFlight chunk = flight.front();
                flight.pop_front();
                [chunk.buffer waitUntilCompleted];
                if (!failure.is_ok()) continue;  // drain what is still queued
                const bool simulated = hooks.fail_after_chunks >= 0 && m.chunks_done >= hooks.fail_after_chunks;
                if (chunk.buffer.status != MTLCommandBufferStatusCompleted || simulated) {
                    failure = simulated ? metal_error("simulated command buffer failure (test hook)", nil)
                                        : metal_error("command buffer failed", chunk.buffer.error);
                    continue;
                }
                std::memcpy(open.data() + chunk.begin, m.open[chunk.slot].contents, chunk.count * sizeof(std::uint16_t));
                finished = chunk.begin + chunk.count;
                if (done) *done = finished;
                ++m.chunks_done;
                const double seconds = chunk.buffer.GPUEndTime - chunk.buffer.GPUStartTime;
                if (seconds > 1e-4) m.rays_per_second = double(chunk.count) * double(samples) / seconds;
            }
            return failure;
        } @catch (NSException* exception) {
            return exception_error(exception);
        }
    }
}

}  // namespace cruth

#endif  // CRUTH_HAS_METAL
