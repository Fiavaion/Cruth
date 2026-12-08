// SPDX-License-Identifier: MIT
#include "cruth/multires.hpp"

#include <string>

#include "cruth/half_edge.hpp"
#include "cruth/parallel.hpp"
#include "cruth/subdivide.hpp"

namespace cruth {

namespace {

// Area-weighted vertex normals of `topology` with its vertices at `positions`.
std::vector<Vec3> normals_at(const Mesh& topology, const std::vector<Vec3>& positions) {
    std::vector<Vec3> normals(positions.size());
    for (std::size_t f = 0; f < topology.face_count(); ++f) {
        const auto face = topology.face(f);
        Vec3 n;  // Newell's method
        for (std::size_t i = 0; i < face.size(); ++i) {
            const Vec3 a = positions[face[i]], b = positions[face[(i + 1) % face.size()]];
            n += Vec3{(a.y - b.y) * (a.z + b.z), (a.z - b.z) * (a.x + b.x), (a.x - b.x) * (a.y + b.y)};
        }
        for (Index v : face) normals[v] += n;
    }
    for (auto& n : normals) n = normalize(n);
    return normals;
}

// A vertex's frame on a smooth surface: its normal, and a tangent towards a
// fixed neighbour, so the frame turns with the surface.
struct Frame {
    Vec3 t, b, n;
    bool ok = false;
};

Frame frame_at(const std::vector<Vec3>& smooth, const std::vector<Vec3>& normals, std::size_t v, Index towards) {
    Frame f;
    f.n = normals[v];
    if (towards == kInvalidIndex || f.n == Vec3{}) return f;
    const Vec3 e = smooth[towards] - smooth[v];
    const Vec3 t = e - f.n * dot(e, f.n);
    if (!(length_squared(t) > 1e-12f * length_squared(e))) return f;  // no edge, or one along the normal
    f.t = normalize(t);
    f.b = cross(f.n, f.t);
    f.ok = true;
    return f;
}

// Moves `level` from the smooth surface `from` onto `to` (both the subdivision
// of the level below, before and after an edit there), keeping each vertex's
// offset from the surface in the surface's own frame: detail turns with the
// form under it. Vertices that sat exactly on the surface stay exactly on it,
// and vertices whose surroundings did not move keep their bits.
void carry_detail(Mesh& level, const std::vector<Vec3>& from, const std::vector<Vec3>& to) {
    auto& p = level.positions;
    if (from.size() != p.size() || to.size() != p.size()) return;

    // The neighbour each vertex's tangent points at: the next corner of the first face it is in.
    std::vector<Index> towards(p.size(), kInvalidIndex);
    for (std::size_t f = 0; f < level.face_count(); ++f) {
        const auto face = level.face(f);
        for (std::size_t i = 0; i < face.size(); ++i) {
            if (towards[face[i]] == kInvalidIndex) towards[face[i]] = face[(i + 1) % face.size()];
        }
    }
    const std::vector<Vec3> n_from = normals_at(level, from), n_to = normals_at(level, to);

    parallel_for(p.size(), [&](std::size_t begin, std::size_t end) {
        for (std::size_t v = begin; v < end; ++v) {
            const Vec3 d = p[v] - from[v];
            if (d == Vec3{}) {
                p[v] = to[v];
                continue;
            }
            const Index a = towards[v];
            if (from[v] == to[v] && n_from[v] == n_to[v] && (a == kInvalidIndex || from[a] == to[a])) continue;
            const Frame f0 = frame_at(from, n_from, v, a), f1 = frame_at(to, n_to, v, a);
            p[v] = f0.ok && f1.ok ? to[v] + f1.t * dot(d, f0.t) + f1.b * dot(d, f0.b) + f1.n * dot(d, f0.n)
                                  : to[v] + d;  // no frame: carry the offset as it is
        }
    });
}

}  // namespace

Status MultiresStack::add_level() {
    if (levels_.empty()) return Error{ErrorCode::InvalidArgument, "multires: no base level"};
    if (level_count() >= kMaxLevels) {
        return Error{ErrorCode::InvalidArgument, "multires: at most " + std::to_string(kMaxLevels) + " levels"};
    }
    auto next = subdivide_catmull_clark(levels_.back());
    if (!next) return next.error();
    levels_.push_back(std::move(next).value());
    return Status::ok();
}

void MultiresStack::truncate(int k) {
    if (k >= 0 && k < level_count()) levels_.resize(std::size_t(k) + 1);
}

void MultiresStack::restore_positions(int k, std::vector<Vec3> positions) {
    if (k < 0 || k >= level_count() || positions.size() != levels_[k].vertex_count()) return;
    levels_[k].positions = std::move(positions);
}

void MultiresStack::set_positions(int k, const std::vector<Vec3>& positions) {
    if (k < 0 || k >= level_count() || positions.size() != levels_[k].vertex_count()) return;

    std::vector<Vec3> delta(positions.size());
    bool changed = false;
    for (std::size_t i = 0; i < positions.size(); ++i) {
        delta[i] = positions[i] - levels_[k].positions[i];
        changed = changed || !(delta[i] == Vec3{});
    }
    if (!changed) return;
    std::vector<Vec3> below = std::move(levels_[k].positions);  // the level under j, before the edit
    levels_[k].positions = positions;

    // Up: each finer level keeps its detail over the level below's smooth
    // surface, which is evaluated before and after with one connectivity build.
    for (int j = k + 1; j < level_count(); ++j) {
        auto he = HalfEdgeMesh::build(levels_[j - 1]);
        if (!he) break;  // cannot happen: the level above was built by the same subdivision
        const std::vector<Vec3> from = catmull_clark_positions(he.value(), below);
        const std::vector<Vec3> to = catmull_clark_positions(he.value(), levels_[j - 1].positions);
        below = levels_[j].positions;
        carry_detail(levels_[j], from, to);
    }

    // Down: coarse vertices are the first vertices of the finer level.
    const int lowest = base_locked_ ? 1 : 0;
    for (int j = k - 1; j >= lowest; --j) {
        auto& p = levels_[j].positions;
        delta.resize(p.size());
        for (std::size_t i = 0; i < p.size(); ++i) p[i] += delta[i];
    }
}

}  // namespace cruth
