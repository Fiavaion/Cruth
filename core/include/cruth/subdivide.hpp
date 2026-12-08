// Cruth core — Catmull-Clark subdivision.
//
// Phase-0 reference implementation used for primitives and as the test oracle
// for the OpenSubdiv-backed multires stack (PRD S-01) that replaces it.
// SPDX-License-Identifier: MIT
#pragma once

#include <span>
#include <vector>

#include "cruth/half_edge.hpp"
#include "cruth/mesh.hpp"
#include "cruth/result.hpp"

namespace cruth {

// One level of Catmull-Clark with smooth boundary rules. Output is all quads.
// Fails with NonManifold if the input cannot be represented as a half-edge mesh.
Result<Mesh> subdivide_catmull_clark(const Mesh& mesh);
Result<Mesh> subdivide_catmull_clark(const Mesh& mesh, int levels);

// The positions one level gives `he`'s topology with its vertices at
// `positions` (one per vertex of `he`): vertex points first, then face points,
// then edge points, as in subdivide_catmull_clark's output. For re-evaluating
// a level without rebuilding its connectivity.
std::vector<Vec3> catmull_clark_positions(const HalfEdgeMesh& he, std::span<const Vec3> positions);

}  // namespace cruth
