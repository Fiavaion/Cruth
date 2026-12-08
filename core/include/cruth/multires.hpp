// Cruth core — multiresolution stack (PRD S-01).
//
// Level k+1 is the Catmull-Clark subdivision of level k's topology, and each
// level stores its own positions. Editing a level propagates:
// - up, in tangent space: each finer level keeps its offset from the smooth
//   surface of the level below, in that surface's own frame (normal, and a
//   tangent towards a fixed neighbour), so detail turns and travels with the
//   form under it. The frame is orthonormal: detail does not scale. A vertex
//   that was never displaced stays exactly on the smooth surface, and a
//   vertex whose surroundings did not move keeps its bits;
// - down, by restricting the displacement to the coarse level's vertices
//   (they keep their indices through subdivision), unless level 0 is locked.
//
// An edit below the top costs two subdivision evaluations and two normal
// passes per finer level, with about five position arrays of the finer level
// held while it runs. OpenSubdiv evaluation replaces the subdivision behind
// the same API.
// SPDX-License-Identifier: MIT
#pragma once

#include <vector>

#include "cruth/mesh.hpp"
#include "cruth/result.hpp"

namespace cruth {

class MultiresStack {
public:
    static constexpr int kMaxLevels = 8;

    MultiresStack() = default;
    explicit MultiresStack(Mesh base) { levels_.push_back(std::move(base)); }

    int level_count() const { return static_cast<int>(levels_.size()); }
    int top() const { return level_count() - 1; }
    const Mesh& level(int k) const { return levels_[k]; }

    bool base_locked() const { return base_locked_; }
    void set_base_locked(bool locked) { base_locked_ = locked; }

    // Appends a subdivided level on top. Fails on non-manifold topology or at kMaxLevels.
    Status add_level();
    // Drops every level above k.
    void truncate(int k);
    // Replaces level k's positions and propagates the change to the other levels.
    void set_positions(int k, const std::vector<Vec3>& positions);
    // Replaces level k's positions as they are, without propagating: for a
    // stack read back from a project file, where every level was saved.
    // Ignored when k or the count does not match.
    void restore_positions(int k, std::vector<Vec3> positions);

private:
    std::vector<Mesh> levels_;
    bool base_locked_ = false;
};

}  // namespace cruth
