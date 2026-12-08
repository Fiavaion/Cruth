// Cruth core — ambient-occlusion rays on the GPU (PRD K-03).
//
// For a batch of points (a ray origin already lifted off the surface, the
// surface normal and the texel index), counts how many of `samples` rays
// within `reach` hit nothing. The sample directions are the CPU baker's
// (cosine-weighted, stratified, golden-angle spiral rotated by a hash of the
// texel index), generated in the kernel so no per-ray data crosses the bus.
//
// Apple only: Metal ray tracing over a primitive acceleration structure of the
// high mesh's triangles (gpu_occlusion_metal.mm, built when CRUTH_HAS_METAL is
// defined). Elsewhere, or on a device without ray tracing, create() fails and
// the caller stays on the CPU. Work goes to the GPU in chunks sized so each
// command buffer runs for about a tenth of a second.
// SPDX-License-Identifier: MIT
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

#include "cruth/bvh.hpp"
#include "cruth/result.hpp"

namespace cruth {

// 28 bytes, laid out as the shader's struct (packed float3s).
struct OcclusionPoint {
    float origin[3];
    float normal[3];
    std::uint32_t texel;  // seeds the per-texel sample rotation
};
static_assert(sizeof(OcclusionPoint) == 28);

class GpuOcclusion {
public:
    // Builds the acceleration structure over the BVH's triangles (the same
    // fan triangulation the CPU rays see). Fails when there is no GPU backend,
    // no ray tracing, or any Metal step fails.
    static Result<std::unique_ptr<GpuOcclusion>> create(const TriangleBVH& bvh);
    ~GpuOcclusion();
    GpuOcclusion(const GpuOcclusion&) = delete;
    GpuOcclusion& operator=(const GpuOcclusion&) = delete;

    // open[i] = rays of points[i] that hit nothing (0..samples). On failure,
    // *done says how many leading points were resolved; the rest are untouched.
    Status trace(std::span<const OcclusionPoint> points, int samples, float reach, std::span<std::uint16_t> open,
                 std::size_t* done);

    struct Impl;

private:
    explicit GpuOcclusion(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Test hooks: a smaller chunk size, a simulated command-buffer failure once
// `fail_after_chunks` chunks have completed (-1 = never), a smaller band of
// texels per GPU hand-over in bake(), and a stand-in for the memory the
// system says is free.
struct GpuOcclusionTestHooks {
    std::size_t max_chunk_points = 0;  // 0 = the backend's own limit
    int fail_after_chunks = -1;
    std::size_t band_texels = 0;         // 0 = bake()'s own band size
    std::uint64_t available_memory = 0;  // 0 = ask the system (iOS; unlimited elsewhere)
};
void set_gpu_occlusion_test_hooks(const GpuOcclusionTestHooks& hooks);
GpuOcclusionTestHooks gpu_occlusion_test_hooks();

}  // namespace cruth
