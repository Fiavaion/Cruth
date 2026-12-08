# Cruth project format

Status: **v0 implemented** (format 0.2, `core/include/cruth/project.hpp`, `core/src/project.cpp`). It is a single binary file that keeps a whole working session, so autosave and "Save Project…" lose nothing but the undo history. The open folder + OpenUSD layout at the end of this page is still the planned interchange format (PRD feature 5); v0 is what the app reads and writes today.

## v0: one `.cruth` file

Uniform Type Identifier `org.cruth.project` (exported by the iPad app), extension `.cruth`, MIME `application/x-cruth-project`.

All integers and floats are little-endian; floats are IEEE-754 binary32 written exactly as they are in memory, so every value round-trips bit for bit.

### Header (16 bytes)

| Offset | Type | Value |
|---|---|---|
| 0 | 8 bytes | magic `CRUTHPRJ` |
| 8 | u16 | major version, 0 |
| 10 | u16 | minor version, 2 (1 before sparse levels) |
| 12 | u32 | reserved, 0 |

A reader refuses a file whose major version is newer than its own, with a message saying that a newer Cruth saved it. A newer minor version still opens: it may only add chunks or append fields to the end of a chunk's payload. A new chunk that a reader must understand to load the file correctly sets the required flag, so an older reader refuses the file ("needs a newer Cruth") instead of loading it wrong: format 0.1 readers refuse a file with `SLVL` chunks this way, and open a 0.2 file whose levels are all `LEVL`. Format 0.2 readers open 0.1 files unchanged. The header has no checksum: a reader checks the magic and the major version and does not depend on the minor version or the reserved word; everything after the header is covered by the chunk checksums.

### Chunks

After the header come chunks until an `END ` chunk. Each chunk is:

| Type | Field |
|---|---|
| 4 bytes | tag (ASCII) |
| u32 | flags: bit 0 = required (a reader that does not know the tag must refuse the file); `SLVL` sets it, every other chunk v0 writes uses 0 |
| u64 | payload length in bytes |
| bytes | payload |
| u32 | CRC-32 (IEEE, as zlib and PNG) of the tag, flags, length and payload, so a damaged tag cannot pass as an unknown chunk to skip |

Readers skip chunks with unknown tags unless the required bit is set, ignore bytes after the fields they know at the end of a payload, and reject a file whose chunks are cut short, whose checksum does not match, that repeats a single chunk, or that has no `END `. Chunks may come in any order; v0 writes them in the order below.

"array of T" below means a u32 count followed by that many T.

| Tag | Present | Payload |
|---|---|---|
| `META` | always | u32 level count (1..8), u32 current level, u32 flags (bit 0: base level locked), u32 reserved |
| `BASE` | always | the topology every level is built from: u32 vertex count, u32 face count, u32 corner count, u32 corners per face (face count of them), u32 vertex indices (corner count of them) |
| `LEVL` | once per level, unless `SLVL` | u32 level, array of float x, y, z: that level's positions |
| `SLVL` | instead of `LEVL` for a level k ≥ 1 when smaller (format 0.2; required bit set) | u32 level k, u32 the level's vertex count, u32 run count, then u32 first vertex, u32 vertex count per run, then float x, y, z for every vertex of every run in run order |
| `MASK` | when something is masked | array of float, one per vertex of the current level (0 = free, 1 = masked) |
| `UVST` | when the base level has seams or UVs | u32 flags (bit 0: UVs stale, bit 1: UVs present), u32 seam count, then u32 a, u32 b per seam edge (a < b, sorted, base vertex ids). With UVs: array of float u, v; array of u32 UV index per face corner (in `BASE` corner order); array of u32 chart id per face; u64 chart count; i32 UDIM tiles; unwrap stats: u64 charts, float texels per unit, float utilisation, float worst stretch, float padding in texels, u32 padding met (0/1), array of float per-tile utilisation |
| `GUID` | when there are guide strokes | u32 stroke count, then per stroke an array of float x, y, z |
| `CAGE` | when a retopology is in progress | array of float x, y, z (cage vertices); u32 face count, u32 corner count, u32 corners per face, u32 vertex indices (as in `BASE`); array of u32 (the contour loop the next contour bridges to); u32 pending quad-pen taps (0..3), then per tap float x, y, z and u32 the cage vertex it reuses (0xFFFFFFFF: none); u32 taps whose order is fixed (1, or 2 while a chain continues from a quad's edge); float weld radius; u32 Mirror X (0/1); float Mirror X centre-line tolerance (0 = the weld radius) |
| `END ` | always, last | empty |

### What it means

- **Multires stack.** Level 0 is the `BASE` topology with `LEVL 0`'s positions. Level k + 1 is the Catmull-Clark subdivision of level k's topology (`core/src/subdivide.cpp`, deterministic), with `LEVL k + 1`'s positions put in place as stored, not recomputed. So the loaded stack is identical to the saved one: same topology, same positions bit for bit. Strokes at the current level that the document had not yet folded into the stack are folded in before writing, exactly as the document folds them on its next command.
- **Sparse levels** (`SLVL`, format 0.2). Sculpting usually leaves most of a level where subdivision put it. For each level k ≥ 1 the writer subdivides level k − 1 as it is stored (positions included) and stores only the vertices whose x, y, z differ bitwise from that subdivision, as maximal runs of consecutive vertex ids. A reader rebuilds the level as that subdivision and overwrites the listed vertices. It writes `SLVL` only when it is smaller than `LEVL` (12 + 8 per run + 12 per stored vertex, against 8 + 12 per vertex), so a level where every vertex moved is a `LEVL` exactly as in format 0.1 and costs nothing extra. Level 0 is always `LEVL`.
  - Exactness: stored vertices come back bit for bit. Unstored vertices come back as the subdivision computed by the loading build: on the same build that is bit-identical to what was saved; a build for another platform or compiler may differ in the last bit of a float, which is accepted.
  - Cost: saving subdivides every level once (on the encoding thread, one subdivided level in memory at a time), about 0.2 s for a 1.5M-vertex top level on an M-series Mac; loading subdivides every level anyway.
- **Mask** belongs to the current level's vertices; missing means nothing is masked.
- **Seams and UVs** belong to level 0. Missing `UVST` means the document never had any; a `UVST` with no seams and no UVs is kept as such.
- **Guides** are the quad remesher's guide strokes, points on the surface.
- **Cage** is the retopology in progress. It is reopened over the document's most detailed level; its own undo history is not kept.
- **Not stored:** the document's undo history, bake results, viewport and brush settings. A loaded document starts with an empty history.

### Reading safely

A truncated, damaged or hostile file gives an error and never crashes, hangs or allocates out of proportion to its size:

- every count is checked against the bytes left in its chunk before anything is allocated for it; files over 2 GB are refused;
- every face index, UV index, chart id, seam vertex, contour vertex and quad-pen vertex is range-checked; face sizes must be at least 3 and add up to the corner count; every seam must be an edge of the base level;
- every position, guide point and cage setting must be finite (the core assumes finite geometry; the unwrap statistics are display-only and taken as they are); mask values must lie in [0, 1];
- the UDIM tile count is 1..4, every UV lies inside its tiles (u in [0, tiles], v in [0, 1], within 0.001), because Bake makes a texture per tile;
- the base level must have at least one face;
- an `SLVL` run table must fit in the bytes left before it is read; runs must have a count of at least 1, lie inside the level's vertex count and be ascending and non-overlapping; the stored positions (the sum of the run counts) must fit in the bytes left and be finite; an `SLVL` for level 0, or a level stored twice (as `LEVL` or `SLVL`), is refused;
- the level vertex counts the subdivision will produce (V + F + E, then 2E + C edges and C faces per level) are checked against the stored levels before anything is subdivided, and the base must be manifold to have more than one level;
- the levels together must fit what a file of full levels could hold (12 bytes per vertex within the 2 GB file limit) and each level's corner count must fit 32 bits, because a sparse level's size in the file says nothing about the level's size in memory.

### Writing safely

The file is written to a temp file beside the target (`<name>.cruth.tmp-…`), flushed and `fsync`ed, then renamed over the target, so a crash mid-write leaves the previous file intact.

### API

- C++: `encode_project`, `decode_project`, `save_project`, `load_project` on a `ProjectSnapshot` (a `Document::Capture` plus guides and an optional `RetopoState`). `Document::capture()` shares the multires stack with the undo history instead of copying it; the document copies the stack before it next edits a shared one.
- C: `cruth_project_capture` (document thread, cheap) → `cruth_project_save` (any thread) → `cruth_project_destroy`; `cruth_project_load` → `cruth_project_make_document`, `cruth_project_copy_guides`, `cruth_project_make_retopo` → `cruth_project_destroy`. `cruth_document_load` also opens a `.cruth` (the document only).
- C++: `project_level_storage` reports, per level, its vertex count, how many positions the file stores and whether it is sparse, from the chunks alone.
- CLI: `cruth-cli info x.cruth` (per level: vertices, faces and positions stored, marked `(sparse)`), `cruth-cli sculpt in.cruth script out.cruth`, and the `save-project PATH` script command.

## Planned: the open project folder (not implemented)

The interchange format stays a plain folder, git-friendly and readable without Cruth:

```
MyHead.cruth/
  project.json          format version, units, object list, finishing-graph settings
  scene.usda            OpenUSD scene: objects, transforms, materials, base meshes (level 0)
  objects/<id>/
    multires/level-N.bin  sparse per-level displacement deltas (little-endian, documented below)
    layers/<layer>.bin    per-level offsets and per-channel paint values
    mask.bin
    retopo/edits.json     manual retopo deltas re-applied by "Re-run"
    uv/<set>.json         seams, pins and packing settings
  brushes/*.json + alphas/*.exr
  materials/*.json
  maps/*.exr, maps/*.png   baked outputs
```

Rules:

- Every binary file has a JSON sidecar or a header stating its version, element type and count.
- Blender's USD importer must open `scene.usda` with no add-on and show the level-0 meshes.
- Writes are atomic per file (write to a temp file, then rename) so autosave cannot corrupt a project.

When it lands, v0 files keep opening; the folder becomes what "Save Project…" writes.
