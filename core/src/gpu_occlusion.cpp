// SPDX-License-Identifier: MIT
// Test hooks for the GPU occlusion backend, and the backend itself where there
// is no Metal (Linux, GCC): it is simply unavailable. With CRUTH_HAS_METAL the
// backend lives in gpu_occlusion_metal.mm instead; both files are always
// compiled in the iPad target, so only one of them may define it.
#include "cruth/gpu_occlusion.hpp"

#include <atomic>

namespace cruth {

namespace {
std::atomic<std::size_t> g_max_chunk_points{0};
std::atomic<int> g_fail_after_chunks{-1};
std::atomic<std::size_t> g_band_texels{0};
std::atomic<std::uint64_t> g_available_memory{0};
}  // namespace

void set_gpu_occlusion_test_hooks(const GpuOcclusionTestHooks& hooks) {
    g_max_chunk_points = hooks.max_chunk_points;
    g_fail_after_chunks = hooks.fail_after_chunks;
    g_band_texels = hooks.band_texels;
    g_available_memory = hooks.available_memory;
}

GpuOcclusionTestHooks gpu_occlusion_test_hooks() {
    return {g_max_chunk_points.load(), g_fail_after_chunks.load(), g_band_texels.load(), g_available_memory.load()};
}

#if !defined(CRUTH_HAS_METAL)

struct GpuOcclusion::Impl {};

GpuOcclusion::GpuOcclusion(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}
GpuOcclusion::~GpuOcclusion() = default;

Result<std::unique_ptr<GpuOcclusion>> GpuOcclusion::create(const TriangleBVH&) {
    return Error{ErrorCode::UnsupportedFormat, "GPU occlusion: this build has no Metal backend"};
}

Status GpuOcclusion::trace(std::span<const OcclusionPoint>, int, float, std::span<std::uint16_t>, std::size_t* done) {
    if (done) *done = 0;
    return Error{ErrorCode::UnsupportedFormat, "GPU occlusion: this build has no Metal backend"};
}

#endif

}  // namespace cruth
