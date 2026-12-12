#pragma once

namespace plana::render_extract {

// The key World asks for before it hands out a writable DepthOfFieldRuntimeComponent (AGENTS.md rule `write-owner`).
// Only engine/render_extract/src includes this header: render_extract.camera_focus is the only writer of the focus it
// pulls.
struct RenderExtractWriteKey {};
inline constexpr RenderExtractWriteKey RenderExtractWrite{};

}  // namespace plana::render_extract
