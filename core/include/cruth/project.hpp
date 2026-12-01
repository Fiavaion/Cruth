// Cruth core — project files (.cruth, format v0; spec/project-format.md).
//
// One little-endian binary file holding a whole working session: every
// multires level bit-exactly, the current level and base lock, the mask, the
// seams and UVs, the guide strokes and a retopology cage in progress. Undo
// history and bake results are not kept.
//
// Layout: a 16-byte header (magic "CRUTHPRJ", u16 major, u16 minor, u32
// reserved) and then chunks until an END chunk. Each chunk is a 4-byte tag, a
// u32 of flags (0), a u64 payload length, the payload and a CRC-32 of the
// payload. Unknown chunks are skipped, so a newer minor version still opens; a
// newer major version is refused with a message saying so.
//
// Saving is split for background writes: capture (cheap, on the document's
// thread) -> encode and write (any thread). Loading checks every count against
// the bytes left before it allocates, every index and every float the core
// needs finite, so a truncated, corrupt or hostile file gives an error.
// SPDX-License-Identifier: MIT
#pragma once

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "cruth/document.hpp"
#include "cruth/retopo.hpp"

namespace cruth {

inline constexpr std::uint16_t kProjectFormatMajor = 0;
inline constexpr std::uint16_t kProjectFormatMinor = 1;

struct ProjectSnapshot {
    Document::Capture document;
    std::vector<std::vector<Vec3>> guides;  // guide strokes for the quad remesher
    std::optional<RetopoState> cage;        // a retopology in progress
};

// True for paths ending in .cruth (any case).
bool is_project_path(std::string_view path);

std::string encode_project(const ProjectSnapshot& project);
Result<ProjectSnapshot> decode_project(std::string_view bytes);

// Writes atomically: a temp file beside `path`, flushed, then renamed over it.
Status save_project(const ProjectSnapshot& project, const std::string& path);
Result<ProjectSnapshot> load_project(const std::string& path);

}  // namespace cruth
