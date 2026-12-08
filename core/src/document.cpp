// SPDX-License-Identifier: MIT
#include "cruth/document.hpp"

#include <algorithm>
#include <atomic>
#include <iterator>

#include "cruth/bake.hpp"
#include "cruth/mesh_io.hpp"
#include "cruth/primitives.hpp"
#include "cruth/project.hpp"
#include "cruth/reproject.hpp"
#include "cruth/uv.hpp"

namespace cruth {

namespace {
constexpr std::size_t kMaxHistory = 256;
}

const char* brush_name(BrushType type) {
    switch (type) {
        case BrushType::Standard: return "Standard";
        case BrushType::Clay: return "Clay";
        case BrushType::Inflate: return "Inflate";
        case BrushType::Smooth: return "Smooth";
        case BrushType::Flatten: return "Flatten";
        case BrushType::Pinch: return "Pinch";
        case BrushType::Crease: return "Crease";
        case BrushType::Grab: return "Grab";
        case BrushType::Mask: return "Mask";
    }
    return "Brush";
}

Document::Document() : Document(make_quad_sphere(5, 1.0f)) {}

Document::Document(Mesh mesh)
    : stack_(std::make_shared<MultiresStack>(mesh)), mesh_(std::move(mesh)), sculptor_(mesh_) {}

std::shared_ptr<const MultiresStack> Document::share_stack(MultiresStack stack) {
    return std::make_shared<MultiresStack>(std::move(stack));
}

MultiresStack& Document::edit_stack() {
    if (stack_.use_count() > 1) {
        stack_ = std::make_shared<MultiresStack>(*stack_);
    } else {
        // Sole owner: a capture read on another thread has been released. The
        // fence orders that thread's reads before the edits that follow.
        std::atomic_thread_fence(std::memory_order_acquire);
    }
    cached_snapshot_.reset();
    return *stack_;
}

Document::Capture Document::capture() const {
    Capture c;
    c.stack = stack_;
    c.level = level_;
    c.base_locked = base_locked_;
    c.uv = uv_;
    if (stack_->level(level_).positions != mesh_.positions) c.pending = mesh_.positions;
    const auto& mask = sculptor_.mask();
    if (std::any_of(mask.begin(), mask.end(), [](float m) { return m != 0.0f; })) c.mask = mask;
    return c;
}

std::shared_ptr<const MultiresStack> Document::folded_stack(const Capture& capture) {
    if (capture.pending.empty()) return capture.stack;
    MultiresStack folded = *capture.stack;
    folded.set_base_locked(capture.base_locked);
    folded.set_positions(capture.level, capture.pending);  // as commit_level folds them
    return share_stack(std::move(folded));
}

Result<std::unique_ptr<Document>> Document::from_capture(const Capture& capture) {
    if (!capture.stack || capture.stack->level_count() < 1) return Error{ErrorCode::InvalidArgument, "capture has no levels"};
    if (capture.level < 0 || capture.level >= capture.stack->level_count()) {
        return Error{ErrorCode::InvalidArgument, "capture level out of range"};
    }
    if (!capture.pending.empty() && capture.pending.size() != capture.stack->level(capture.level).vertex_count()) {
        return Error{ErrorCode::InvalidArgument, "capture positions do not match the current level"};
    }
    std::shared_ptr<const MultiresStack> stack = folded_stack(capture);
    const Mesh& current = stack->level(capture.level);
    if (!capture.mask.empty() && capture.mask.size() != current.vertex_count()) {
        return Error{ErrorCode::InvalidArgument, "mask does not match the current level"};
    }
    if (capture.uv && capture.uv->uv && !capture.uv->uv->matches(stack->level(0))) {
        return Error{ErrorCode::InvalidArgument, "UVs do not match the base level"};
    }
    auto doc = std::make_unique<Document>(current);
    // Every shared stack comes from share_stack (a non-const object), so the
    // document may edit it in place once it is the only owner.
    doc->stack_ = std::const_pointer_cast<MultiresStack>(std::move(stack));
    doc->level_ = capture.level;
    doc->base_locked_ = capture.base_locked;
    doc->uv_ = capture.uv;
    if (!capture.mask.empty()) doc->sculptor_.mask() = capture.mask;
    return doc;
}

Result<std::unique_ptr<Document>> Document::load(const std::string& path) {
    if (is_project_path(path)) {
        auto project = load_project(path);
        if (!project) return project.error();
        return from_capture(project.value().document);
    }
    auto mesh = load_mesh(path);
    if (!mesh) return mesh.error();
    return std::make_unique<Document>(std::move(mesh).value());
}

Status Document::save(const std::string& path) const {
    if (is_project_path(path)) return save_project(ProjectSnapshot{capture(), {}, {}}, path);
    return save_mesh(mesh_, path);
}

void Document::push(Entry entry) {
    history_.resize(cursor_);  // drop the redo branch
    history_.push_back(std::move(entry));
    if (history_.size() > kMaxHistory) history_.erase(history_.begin());
    cursor_ = history_.size();
}

// Folds strokes made at the current level into the multires stack.
void Document::commit_level() {
    if (in_stroke()) end_stroke();
    if (stack_->level(level_).positions != mesh_.positions) {
        MultiresStack& stack = edit_stack();
        stack.set_base_locked(base_locked_);
        stack.set_positions(level_, mesh_.positions);
    }
}

Document::Snapshot Document::snapshot() {
    commit_level();
    if (!cached_snapshot_) cached_snapshot_ = std::make_shared<const State>(State{stack_, level_, uv_});
    return cached_snapshot_;
}

void Document::restore(const Snapshot& state) {
    stack_ = std::const_pointer_cast<MultiresStack>(state->stack);  // from share_stack
    level_ = state->level;
    uv_ = state->uv;
    ++uv_revision_;
    cached_snapshot_ = state;
    mesh_ = stack_->level(level_);
    sculptor_.rebuild();
    sculptor_.clear_mask();  // vertex ids changed, so the old mask is meaningless
    ++topology_revision_;
}

void Document::apply_state(State state, std::string label) {
    Snapshot before = snapshot();
    Snapshot after = std::make_shared<const State>(std::move(state));
    restore(after);
    push({std::move(label), StateSwap{std::move(before), std::move(after)}});
}

void Document::set_mesh(Mesh mesh, std::string label) {
    State next{share_stack(MultiresStack(std::move(mesh))), 0, nullptr};  // new topology: no seams, no UVs
    apply_state(std::move(next), std::move(label));
}

void Document::begin_stroke(const BrushSettings& brush) {
    if (in_stroke()) end_stroke();
    stroke_label_ = brush_name(brush.type);
    sculptor_.begin_stroke(brush);
}

void Document::add_stroke_sample(const StrokeSample& sample) { sculptor_.add_sample(sample); }

void Document::end_stroke() {
    if (!in_stroke()) return;
    SculptDelta delta = sculptor_.end_stroke();
    if (!delta.empty()) push({stroke_label_, std::move(delta)});
}

Status Document::subdivide(int levels) {
    if (levels < 1) return Error{ErrorCode::InvalidArgument, "levels must be >= 1"};
    commit_level();
    MultiresStack stack = *stack_;
    for (int i = 0; i < levels; ++i) {
        auto status = stack.add_level();
        if (!status) return status;
    }
    const int top = stack.top();
    // Level 0 keeps its topology, so seams and UVs stay.
    apply_state(State{share_stack(std::move(stack)), top, uv_}, "Subdivide");
    return Status::ok();
}

Status Document::set_level(int level) {
    if (level < 0 || level >= level_count()) return Error{ErrorCode::InvalidArgument, "no such multires level"};
    if (level == level_) return Status::ok();
    commit_level();
    apply_state(State{stack_, level, uv_}, "Level " + std::to_string(level));
    return Status::ok();
}

Result<VoxelRemeshStats> Document::voxel_remesh(const VoxelRemeshOptions& options) {
    commit_level();
    VoxelRemeshStats stats;
    auto result = cruth::voxel_remesh(mesh_, options, &stats);
    if (!result) return result.error();
    set_mesh(std::move(result).value(), "Voxel remesh");
    return stats;
}

Status Document::replace_keeping_detail(Mesh low, int detail_levels, std::string label) {
    if (detail_levels < 0 || detail_levels >= MultiresStack::kMaxLevels) {
        return Error{ErrorCode::InvalidArgument, "detail levels must be 0.." + std::to_string(MultiresStack::kMaxLevels - 1)};
    }
    commit_level();
    const Mesh& sculpt = stack_->level(stack_->top());
    MultiresStack stack(std::move(low));  // new topology: no seams, no UVs
    if (detail_levels > 0) {
        for (int i = 0; i < detail_levels; ++i) {
            auto added = stack.add_level();
            if (!added) return added;
        }
        // Project the finest level onto the old sculpt. The base stays as
        // given; the levels in between follow by restriction (commit_level
        // sets the document's lock before any later fold).
        Mesh top = stack.level(stack.top());
        const TriangleBVH target(sculpt);
        project_onto(top, target, 0.05f * length(sculpt.bounds().size()));
        stack.set_base_locked(true);
        stack.set_positions(stack.top(), top.positions);
    }
    const int level = stack.top();
    apply_state(State{share_stack(std::move(stack)), level, nullptr}, std::move(label));
    return Status::ok();
}

Result<QuadRemeshStats> Document::quad_remesh(const QuadRemeshOptions& options, int detail_levels) {
    commit_level();
    QuadRemeshStats stats;
    // Remesh the most detailed level so fine forms guide the field.
    auto result = cruth::quad_remesh(stack_->level(stack_->top()), options, &stats);
    if (!result) return result.error();
    auto s = replace_keeping_detail(std::move(result).value(), detail_levels, "Quad remesh");
    if (!s) return s.error();
    return stats;
}

const Mesh& Document::sculpt_reference() {
    commit_level();
    return stack_->level(stack_->top());
}

Status Document::adopt_retopology(Mesh low, int detail_levels, std::string label) {
    if (low.face_count() == 0 || !low.is_valid()) return Error{ErrorCode::InvalidArgument, "retopology mesh is empty or invalid"};
    return replace_keeping_detail(std::move(low), detail_levels, std::move(label));
}

DecimateStats Document::decimate(std::size_t target_triangles) {
    commit_level();
    DecimateOptions options;
    options.target_triangles = target_triangles;
    DecimateStats stats;
    Mesh reduced = cruth::decimate(mesh_, options, &stats);
    set_mesh(std::move(reduced), "Decimate");
    return stats;
}

RepairLog Document::repair_for_print(const RepairOptions& options) {
    commit_level();
    Mesh repaired = mesh_;
    RepairLog log = cruth::repair_for_print(repaired, options);
    set_mesh(std::move(repaired), "Repair for print");
    return log;
}

namespace {

Result<BakedAsset> bake_asset(Mesh low, UVSet uv, const Mesh& high, std::span<const BakeMap> maps,
                              const BakeOptions& options) {
    BakedAsset asset;
    auto baked = bake(low, uv, high, maps, options, &asset.stats);
    if (!baked) return baked.error();
    asset.maps = std::move(baked).value();
    asset.low = std::move(low);
    asset.uv = std::move(uv);
    asset.resolution = std::clamp(options.resolution, 16, 8192);
    return asset;
}

}  // namespace

Result<std::vector<std::string>> write_baked_asset(const BakedAsset& asset, const std::string& directory,
                                                   const std::string& name) {
    std::vector<std::string> files;
    const std::string base = directory + "/" + name;
    // Triangles and vn, to match what the normal map was baked against.
    auto s = write_file_bytes(base + ".obj", write_baked_asset_obj(asset.low, asset.uv));
    if (!s) return s.error();
    files.push_back(base + ".obj");
    const bool udim = asset.uv.tiles > 1;
    for (const auto& m : asset.maps) {
        const bool displacement = m.map == BakeMap::Height || m.map == BakeMap::VectorDisplacement;
        const std::string tile = udim ? "." + std::to_string(1001 + m.tile) : "";
        const std::string path = base + "_" + bake_map_name(m.map) + tile + (displacement ? ".exr" : ".png");
        const ImageFormat fmt = displacement ? ImageFormat::ExrFloat
                                : m.map == BakeMap::AmbientOcclusion || m.map == BakeMap::Cavity ? ImageFormat::Png8
                                                                                                  : ImageFormat::Png16;
        auto w = m.map == BakeMap::Curvature ? write_image(encode_curvature(m), path, fmt) : write_image(m.image, path, fmt);
        if (!w) return w.error();
        files.push_back(path);
    }
    return files;
}

Result<GameAssetReport> Document::export_game_asset(const std::string& directory, const GameAssetOptions& options) {
    commit_level();
    const Mesh& high = stack_->level(stack_->top());
    DecimateOptions d;
    d.target_triangles = std::max<std::size_t>(options.target_triangles, 16);
    Mesh low = high.triangle_count() > d.target_triangles ? cruth::decimate(high, d) : high;

    UnwrapOptions u;
    u.resolution = options.texture_size;
    UnwrapStats ustats;
    auto uv = auto_unwrap(low, u, &ustats);
    if (!uv) return uv.error();

    std::vector<BakeMap> maps{BakeMap::TangentNormal, BakeMap::Height};
    if (options.ambient_occlusion) maps.push_back(BakeMap::AmbientOcclusion);
    BakeOptions b;
    b.resolution = options.texture_size;
    b.ao_samples = options.ao_samples;
    auto asset = bake_asset(std::move(low), std::move(uv).value(), high, maps, b);
    if (!asset) return asset.error();
    auto files = write_baked_asset(asset.value(), directory, options.name);
    if (!files) return files.error();

    GameAssetReport report;
    report.triangles = asset.value().low.triangle_count();
    report.charts = ustats.charts;
    report.texels = asset.value().stats.texels;
    report.misses = asset.value().stats.misses;
    report.files = std::move(files).value();
    return report;
}

// UV and bake stage ----------------------------------------------------------

const Mesh& Document::base_mesh() {
    commit_level();
    return stack_->level(0);
}

const std::vector<MeshEdge>& Document::seams() const {
    static const std::vector<MeshEdge> kNone;
    return uv_ ? uv_->seams : kNone;
}

const UVSet* Document::base_uv() const { return uv_ && uv_->uv ? &*uv_->uv : nullptr; }
bool Document::uv_stale() const { return uv_ && uv_->stale; }

const UnwrapStats& Document::unwrap_stats() const {
    static const UnwrapStats kNone;
    return uv_ && uv_->uv ? uv_->stats : kNone;
}

void Document::set_uv_state(UvSnapshot uv) {
    uv_ = std::move(uv);
    ++uv_revision_;
    cached_snapshot_.reset();  // snapshots carry the UV state
}

void Document::apply_uv_state(UvState next, std::string label) {
    commit_level();
    UvSnapshot before = uv_;
    UvSnapshot after = std::make_shared<const UvState>(std::move(next));
    set_uv_state(after);
    push({std::move(label), UvSwap{std::move(before), std::move(after)}});
}

const TriangleBVH& Document::base_bvh() {
    const Mesh& base = base_mesh();
    if (base_bvh_key_ != topology_revision_) {
        base_bvh_.build(base);
        base_adjacency_ = VertexAdjacency::build(base);
        base_bvh_key_ = topology_revision_;
        base_bvh_geometry_ = geometry_revision();
    } else if (base_bvh_geometry_ != geometry_revision()) {
        base_bvh_.refit(base.positions);
        base_bvh_geometry_ = geometry_revision();
    }
    return base_bvh_;
}

Result<SeamEdit> Document::edit_seams(std::span<const MeshEdge> edges, bool erase, std::string label) {
    const std::size_t vertices = base_mesh().vertex_count();
    std::vector<MeshEdge> change;
    change.reserve(edges.size());
    for (auto [a, b] : edges) {
        if (a == b || a >= vertices || b >= vertices) return Error{ErrorCode::InvalidArgument, "seam edge out of range"};
        change.push_back({std::min(a, b), std::max(a, b)});
    }
    std::sort(change.begin(), change.end());
    change.erase(std::unique(change.begin(), change.end()), change.end());

    const std::vector<MeshEdge>& current = seams();
    std::vector<MeshEdge> next;
    if (erase) {
        std::set_difference(current.begin(), current.end(), change.begin(), change.end(), std::back_inserter(next));
    } else {
        std::set_union(current.begin(), current.end(), change.begin(), change.end(), std::back_inserter(next));
    }
    SeamEdit edit;
    edit.edges_changed = erase ? current.size() - next.size() : next.size() - current.size();
    if (edit.edges_changed == 0) return edit;
    UvState state = uv_ ? *uv_ : UvState{};
    state.seams = std::move(next);
    state.stale = state.uv.has_value();
    apply_uv_state(std::move(state), std::move(label));
    return edit;
}

Result<SeamEdit> Document::paint_seam(std::span<const Vec3> points, bool erase) {
    if (points.empty()) return Error{ErrorCode::InvalidArgument, "seam stroke has no points"};
    const TriangleBVH& tree = base_bvh();
    const SeamPath path = seam_path(stack_->level(0), base_adjacency_, tree, points);
    auto edit = edit_seams(path.edges, erase, erase ? "Erase seam" : "Paint seam");
    if (edit) edit.value().segments_skipped = path.segments_skipped;
    return edit;
}

Result<SeamEdit> Document::tap_seam(Vec3 point, bool erase) {
    const TriangleBVH& tree = base_bvh();
    const MeshEdge e = nearest_edge(stack_->level(0), tree, point);
    if (e.first == kInvalidIndex) return Error{ErrorCode::InvalidArgument, "the base mesh has no edges"};
    return edit_seams(std::span<const MeshEdge>(&e, 1), erase, erase ? "Erase seam" : "Add seam");
}

void Document::clear_seams() {
    if (seams().empty()) return;
    UvState state = *uv_;
    state.seams.clear();
    state.stale = state.uv.has_value();
    apply_uv_state(std::move(state), "Clear seams");
}

Result<UnwrapStats> Document::unwrap(UnwrapOptions options) {
    const Mesh& base = base_mesh();
    options.seams = seams();
    options.face_groups.clear();
    UvState state;
    auto uv = auto_unwrap(base, options, &state.stats);
    if (!uv) return uv.error();
    state.seams = seams();
    state.uv = std::move(uv).value();
    UnwrapStats stats = state.stats;
    apply_uv_state(std::move(state), "Unwrap");
    return stats;
}

const std::vector<float>& Document::uv_layout() const {
    if (uv_layout_revision_ != uv_revision_) {
        const UVSet* uv = base_uv();
        uv_layout_ = uv ? uv_layout_segments(stack_->level(0), *uv) : std::vector<float>{};
        uv_layout_revision_ = uv_revision_;
    }
    return uv_layout_;
}

Result<BakedAsset> Document::bake(const DocumentBakeOptions& options) {
    if (options.maps.empty()) return Error{ErrorCode::InvalidArgument, "bake: no maps requested"};
    if (options.resolution < 16 || options.resolution > 8192) {
        return Error{ErrorCode::InvalidArgument, "bake: texture size must be 16..8192"};
    }
    const Mesh& low = base_mesh();
    const UVSet* uv = base_uv();
    if (!uv) return Error{ErrorCode::InvalidArgument, "bake: the base level has no UVs yet; unwrap first"};
    if (!uv->matches(low)) return Error{ErrorCode::Internal, "bake: stored UVs do not match the base level"};
    BakeOptions b;
    b.resolution = options.resolution;
    b.ao_samples = std::max(1, options.ao_samples);
    b.max_distance = std::max(0.0f, options.max_distance);
    b.use_gpu = options.use_gpu;
    auto asset = bake_asset(low, *uv, stack_->level(stack_->top()), options.maps, b);
    if (!asset) return asset.error();
    asset.value().self_bake = level_count() == 1;
    asset.value().uv_stale = uv_stale();
    return asset;
}

PrintReport Document::check_printability() const { return cruth::check_printability(mesh_, &bvh()); }

void Document::clear_mask() { sculptor_.clear_mask(); }
void Document::invert_mask() { sculptor_.invert_mask(); }

const std::vector<Index>& Document::edges() const {
    if (edges_topology_ != topology_revision_) {
        edges_ = mesh_.unique_edges();
        edges_topology_ = topology_revision_;
    }
    return edges_;
}

const TriangleBVH& Document::bvh() const {
    if (bvh_topology_ != topology_revision_) {
        bvh_.build(mesh_);
        bvh_topology_ = topology_revision_;
        ++bvh_updates_.builds;
    } else if (bvh_geometry_ != geometry_revision()) {
        // Strokes and their undo move a few vertices each: refit only around
        // them. If the journal lost track (rebuild, overflow), refit it all.
        auto moved = sculptor_.moved_since(bvh_journal_);
        if (moved && bvh_.refit(mesh_.positions, *moved)) {
            ++bvh_updates_.partial_refits;
        } else {
            if (!moved) bvh_.refit(mesh_.positions);
            ++bvh_updates_.full_refits;
        }
    }
    bvh_geometry_ = geometry_revision();
    bvh_journal_ = sculptor_.journal_end();
    return bvh_;
}

std::optional<RayHit> Document::raycast(Vec3 origin, Vec3 direction) const {
    return bvh().raycast(origin, direction);
}

bool Document::undo() {
    if (in_stroke()) end_stroke();
    if (!can_undo()) return false;
    Entry& e = history_[--cursor_];
    if (auto* d = std::get_if<SculptDelta>(&e.change)) {
        sculptor_.apply(*d, false);
    } else if (auto* u = std::get_if<UvSwap>(&e.change)) {
        set_uv_state(u->before);
    } else {
        restore(std::get<StateSwap>(e.change).before);
    }
    return true;
}

bool Document::redo() {
    if (in_stroke()) end_stroke();
    if (!can_redo()) return false;
    Entry& e = history_[cursor_++];
    if (auto* d = std::get_if<SculptDelta>(&e.change)) {
        sculptor_.apply(*d, true);
    } else if (auto* u = std::get_if<UvSwap>(&e.change)) {
        set_uv_state(u->after);
    } else {
        restore(std::get<StateSwap>(e.change).after);
    }
    return true;
}

std::string Document::undo_label() const { return can_undo() ? history_[cursor_ - 1].label : std::string(); }
std::string Document::redo_label() const { return can_redo() ? history_[cursor_].label : std::string(); }

}  // namespace cruth
