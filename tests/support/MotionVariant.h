#pragma once

// One locomotion variant of the Third Person Sample player for the motion quality test (TestMotionQuality.cpp): which
// fields of the player's components it changes (graph file, turn speed, transition half-life), which fields of that
// graph and which tuning fields, read from a <id>.variant.json file. The committed setups live in
// tests/games/third_person_sample/motion_variants/; experiments live anywhere else (scratch/variants/<date>/) and run
// with PLANA_MOTION_VARIANTS_DIR.
//
//   {
//       "title": "Hybrid, softer capsule turn",
//       "player_components": {                            // the agent's entity_patch on the player
//           "AnimationGraphPlayer": {"graph": "engine://animation_graphs/humanoid_hybrid.animgraph.json"}, "Animator":
//           {"transition_half_life_sec": 0.1}, "CharacterController": {"turn_speed_deg_per_sec": 450.0}
//       },
//       "flat_only": true,                                // skip stairs and slopes
//       "tuning_patches": [                               // the agent's tuning_patch, applied in order
//           {"domain": "animation", "fields": {"lod_enabled": false}}
//       ],
//       "graph_patch": {"blend_weight_half_life_sec": 0.1}  // merged over the player's graph file
//   }

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "TestAnimationGraphs.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

namespace plana::test {

// The file name ending that marks a variant file; the rest of the name is the variant's id.
inline constexpr std::string_view MotionVariantFileSuffix = ".variant.json";
// A night's run measures this many variants at most (each takes minutes).
inline constexpr usize MaxMotionVariantsPerRun = 10;

struct MotionTuningPatch {
    std::string Domain;
    core::Json Fields = core::Json::MakeObject();
};

struct MotionVariant {
    // The file name without MotionVariantFileSuffix: names the result and baseline files.
    std::string Id;
    std::string Title;
    // Component name -> fields, applied to the player first (empty: the scene's own).
    core::Json PlayerComponents = core::Json::MakeObject();
    // Stairs and slopes are measured only when false.
    bool FlatOnly = false;
    std::vector<MotionTuningPatch> TuningPatches;
    // Fields merged over the graph file the player plays (after PlayerComponents); empty: the file as it is.
    core::Json GraphPatch = core::Json::MakeObject();
};

// Reads one variant from its file's JSON. Unknown keys, a patch without a domain and fields that are not an object
// are errors.
[[nodiscard]] inline bool ParseMotionVariant(
    const core::Json& Root,
    std::string Id,
    MotionVariant& OutVariant,
    std::string& OutError
) {
    MotionVariant Parsed;
    Parsed.Id = std::move(Id);
    core::JsonObjectReader Reader(Root, Parsed.Id);
    Reader.ReadRequired("title", Parsed.Title);
    Reader.ReadRaw("player_components", Parsed.PlayerComponents);
    Reader.Read("flat_only", Parsed.FlatOnly);
    Reader.ReadArray("tuning_patches", Parsed.TuningPatches, [](core::JsonObjectReader& Item, MotionTuningPatch& Out) {
        Item.ReadRequired("domain", Out.Domain);
        Item.ReadRaw("fields", Out.Fields);
    });
    Reader.ReadRaw("graph_patch", Parsed.GraphPatch);
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        OutError = std::move(Read).error().Message;
        return false;
    }
    if (!Parsed.PlayerComponents.IsObject()) {
        OutError = std::format("{}: \"player_components\" must be an object of components", Parsed.Id);
        return false;
    }
    if (!Parsed.GraphPatch.IsObject()) {
        OutError = std::format("{}: \"graph_patch\" must be an object of graph fields", Parsed.Id);
        return false;
    }
    for (const MotionTuningPatch& Patch : Parsed.TuningPatches) {
        if (!Patch.Fields.IsObject() || Patch.Fields.IsEmpty()) {
            OutError = std::format("{}: the {} patch needs a non-empty \"fields\" object", Parsed.Id, Patch.Domain);
            return false;
        }
    }
    OutVariant = std::move(Parsed);
    return true;
}

[[nodiscard]] inline std::optional<MotionVariant> ReadMotionVariantFile(
    const std::filesystem::path& Path,
    std::string& OutError
) {
    const std::string FileName = Path.filename().string();
    if (!FileName.ends_with(MotionVariantFileSuffix)) {
        OutError = std::format("{} does not end in {}", Path.string(), MotionVariantFileSuffix);
        return std::nullopt;
    }
    std::ifstream File(Path, std::ios::binary);
    if (!File) {
        OutError = std::format("cannot read {}", Path.string());
        return std::nullopt;
    }
    const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    const std::optional<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        OutError = std::format("{} is not valid JSON", Path.string());
        return std::nullopt;
    }
    MotionVariant Variant;
    if (!ParseMotionVariant(
            *Root,
            FileName.substr(0, FileName.size() - MotionVariantFileSuffix.size()),
            Variant,
            OutError
        )) {
        return std::nullopt;
    }
    return Variant;
}

// Every variant file in Directory, sorted by name.
[[nodiscard]] inline std::vector<std::filesystem::path> ListMotionVariantFiles(const std::filesystem::path& Directory) {
    std::vector<std::filesystem::path> Paths;
    std::error_code Error;
    for (const auto& Entry : std::filesystem::directory_iterator(Directory, Error)) {
        if (Entry.is_regular_file() && Entry.path().filename().string().ends_with(MotionVariantFileSuffix)) {
            Paths.push_back(Entry.path());
        }
    }
    std::ranges::sort(Paths);
    return Paths;
}

// Patches the player's components like the agent's entity_patch, merges the graph patch over the player's graph file,
// then applies the tuning patches through the tuning registry like the agent's tuning_patch. The first failure stops
// and names the patch.
[[nodiscard]] inline bool ApplyMotionVariant(
    runtime::Runtime& Engine,
    world::EntityId Player,
    const MotionVariant& Variant,
    std::string& OutError
) {
    world::World& World = Engine.GetWorld();
    if (const core::Result<void> Patched =
            World.ApplyEntityComponentsJson(Player, Variant.PlayerComponents, core::FieldFlags::LiveTunable);
        !Patched) {
        OutError = std::format("{}: player_components: {}", Variant.Id, Patched.error().Message);
        return false;
    }
    const auto* GraphPlayer = World.TryGet<anim::AnimationGraphPlayerComponent>(Player);
    if (GraphPlayer == nullptr) {
        OutError = "the player needs an AnimationGraphPlayer";
        return false;
    }
    if (!Variant.GraphPatch.IsEmpty()) {
        if (const core::Result<void> Loaded = LoadPatchedGraph(
                Engine.GetAnimationEngine().GetAnimationGraphs(),
                Engine.GetVfs(),
                GraphPlayer->Graph.GetPath(),
                Variant.GraphPatch
            );
            !Loaded) {
            OutError = std::format("{}: graph_patch: {}", Variant.Id, Loaded.error().Message);
            return false;
        }
    }
    for (const MotionTuningPatch& Patch : Variant.TuningPatches) {
        if (const core::Result<core::Json> Patched =
                Engine.GetTuningDomainRegistry().PatchDomain(Patch.Domain, Patch.Fields);
            !Patched) {
            OutError = std::format("{}: {} patch failed: {}", Variant.Id, Patch.Domain, Patched.error().Message);
            return false;
        }
    }
    return true;
}

}  // namespace plana::test
