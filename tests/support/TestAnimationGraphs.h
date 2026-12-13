#pragma once

// The engine's animation graphs of the standard skeleton (content/animation_graphs/) by name, and variants of them made
// for one test.

#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "plana/anim/AnimationGraph.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"

namespace plana::test {

inline constexpr std::string_view BlendSpaceGraph = "engine://animation_graphs/humanoid_blend_space.animgraph.json";
inline constexpr std::string_view HybridGraph = "engine://animation_graphs/humanoid_hybrid.animgraph.json";
inline constexpr std::string_view MotionMatchingGraph =
    "engine://animation_graphs/humanoid_motion_matching.animgraph.json";
// Motion matching without the turn takes, root follow and gait rules of MotionMatchingGraph.
inline constexpr std::string_view BasicMotionMatchingGraph =
    "engine://animation_graphs/humanoid_motion_matching_basic.animgraph.json";

// Loads the graph file at Path with Patch merged over it (JSON merge patch) into Graphs under the same path.
[[nodiscard]] inline core::Result<void> LoadPatchedGraph(
    anim::AnimationGraphLibrary& Graphs,
    const platform::VirtualFileSystem& Vfs,
    std::string_view Path,
    const core::Json& Patch
) {
    std::string Text;
    if (!Vfs.ReadText(Path, Text)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no graph file '{}'", Path));
    }
    std::optional<core::Json> Root = core::Json::Parse(Text);
    if (!Root.has_value()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not valid JSON", Path));
    }
    Root->MergePatch(Patch);
    return Graphs.FromJson(Path, *Root);
}

}  // namespace plana::test
