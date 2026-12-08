#pragma once

// One locomotion variant of the Third Person Sample player for the motion quality test (TestMotionQuality.cpp): which
// animation graph and character tuning profiles it uses and which tuning fields it patches, read from a
// <id>.variant.json file. The committed setups live in tests/games/third_person_sample/motion_variants/ next to their
// <id>.baseline.json; experiments live anywhere else (scratch/variants/<date>/) and run with PLANA_MOTION_VARIANTS_DIR.
//
//   {
//       "title": "Hybrid, softer capsule turn",
//       "animation_graph_profile": "hybrid_o3de",          // empty or absent: the scene's own
//       "character_tuning_profile": "",                   // empty or absent: the scene's own
//       "flat_only": true,                                // skip stairs and slopes
//       "tuning_patches": [                               // the agent's tuning_patch, applied in order
//           {"domain": "character", "fields": {"turn_speed_deg_per_sec": 450.0}}   // no profile: the player's
//       ]
//   }

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/physics/CharacterComponents.h"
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
    // Empty: for "character" and "animation_graph", the profile the player uses (after the variant's own profile
    // choice); for other domains, their default profile.
    std::string Profile;
    nlohmann::json Fields = nlohmann::json::object();
};

struct MotionVariant {
    // The file name without MotionVariantFileSuffix: names the result and baseline files.
    std::string Id;
    std::string Title;
    // Empty: the scene's own.
    std::string AnimationGraphProfile;
    std::string CharacterTuningProfile;
    // Stairs and slopes are measured only when false.
    bool FlatOnly = false;
    std::vector<MotionTuningPatch> TuningPatches;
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
    Reader.Read("animation_graph_profile", Parsed.AnimationGraphProfile);
    Reader.Read("character_tuning_profile", Parsed.CharacterTuningProfile);
    Reader.Read("flat_only", Parsed.FlatOnly);
    Reader.ReadArray("tuning_patches", Parsed.TuningPatches, [](core::JsonObjectReader& Item, MotionTuningPatch& Out) {
        Item.ReadRequired("domain", Out.Domain);
        Item.Read("profile", Out.Profile);
        Item.ReadRaw("fields", Out.Fields);
    });
    if (!Reader.Finish(OutError)) {
        return false;
    }
    for (const MotionTuningPatch& Patch : Parsed.TuningPatches) {
        if (!Patch.Fields.is_object() || Patch.Fields.empty()) {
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

// Sets the player's profiles and applies the patches through the tuning registry, the path of the agent's
// tuning_patch. The first failure stops and names the patch.
[[nodiscard]] inline bool ApplyMotionVariant(
    runtime::Runtime& Engine,
    world::EntityId Player,
    const MotionVariant& Variant,
    std::string& OutError
) {
    world::World& World = Engine.GetWorld();
    auto* Animator = World.TryGet<anim::AnimatorComponent>(Player);
    auto* Character = World.TryGet<physics::CharacterControllerComponent>(Player);
    if (Animator == nullptr || Character == nullptr) {
        OutError = "the player needs an Animator and a CharacterController";
        return false;
    }
    if (!Variant.AnimationGraphProfile.empty()) {
        Animator->AnimationGraphProfile = Variant.AnimationGraphProfile;
    }
    if (!Variant.CharacterTuningProfile.empty()) {
        Character->TuningProfile = Variant.CharacterTuningProfile;
    }
    for (const MotionTuningPatch& Patch : Variant.TuningPatches) {
        std::string Profile = Patch.Profile;
        if (Profile.empty() && Patch.Domain == "character") {
            Profile = Character->TuningProfile;
        } else if (Profile.empty() && Patch.Domain == "animation_graph") {
            Profile = Animator->AnimationGraphProfile;
        }
        nlohmann::json Result;
        std::string PatchError;
        if (!Engine.GetTuningDomainRegistry().PatchDomain(Patch.Domain, Patch.Fields, Profile, Result, PatchError)) {
            OutError = std::format("{}: {} patch failed: {}", Variant.Id, Patch.Domain, PatchError);
            return false;
        }
    }
    return true;
}

}  // namespace plana::test
