#include "plana/physics/SurfaceType.h"

#include <algorithm>
#include <format>
#include <nlohmann/json.hpp>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"

namespace plana::physics {

const char* SurfaceTypeToString(SurfaceType Type) noexcept {
    switch (Type) {
        case SurfaceType::Default:
            return "Default";
        case SurfaceType::Asphalt:
            return "Asphalt";
        case SurfaceType::Concrete:
            return "Concrete";
        case SurfaceType::Dirt:
            return "Dirt";
        case SurfaceType::Grass:
            return "Grass";
        case SurfaceType::Gravel:
            return "Gravel";
        case SurfaceType::Sand:
            return "Sand";
        case SurfaceType::Metal:
            return "Metal";
        case SurfaceType::Wood:
            return "Wood";
        case SurfaceType::Glass:
            return "Glass";
        case SurfaceType::Water:
            return "Water";
        case SurfaceType::Ice:
            return "Ice";
        case SurfaceType::Rubber:
            return "Rubber";
        case SurfaceType::Character:
            return "Character";
        case SurfaceType::Count:
        default:
            return "Default";
    }
}

bool TryParseSurfaceType(std::string_view Name, SurfaceType& OutType) noexcept {
    for (u8 Index = 0; Index < static_cast<u8>(SurfaceType::Count); ++Index) {
        const auto Candidate = static_cast<SurfaceType>(Index);
        if (Name == SurfaceTypeToString(Candidate)) {
            OutType = Candidate;
            return true;
        }
    }
    return false;
}

std::span<const core::EnumEntry> GetSurfaceTypeEnumEntries() {
    static const std::array<core::EnumEntry, static_cast<usize>(SurfaceType::Count)> Options = {{
        {.Name = "Default", .Value = static_cast<i64>(SurfaceType::Default)},
        {.Name = "Asphalt", .Value = static_cast<i64>(SurfaceType::Asphalt)},
        {.Name = "Concrete", .Value = static_cast<i64>(SurfaceType::Concrete)},
        {.Name = "Dirt", .Value = static_cast<i64>(SurfaceType::Dirt)},
        {.Name = "Grass", .Value = static_cast<i64>(SurfaceType::Grass)},
        {.Name = "Gravel", .Value = static_cast<i64>(SurfaceType::Gravel)},
        {.Name = "Sand", .Value = static_cast<i64>(SurfaceType::Sand)},
        {.Name = "Metal", .Value = static_cast<i64>(SurfaceType::Metal)},
        {.Name = "Wood", .Value = static_cast<i64>(SurfaceType::Wood)},
        {.Name = "Glass", .Value = static_cast<i64>(SurfaceType::Glass)},
        {.Name = "Water", .Value = static_cast<i64>(SurfaceType::Water)},
        {.Name = "Ice", .Value = static_cast<i64>(SurfaceType::Ice)},
        {.Name = "Rubber", .Value = static_cast<i64>(SurfaceType::Rubber)},
        {.Name = "Character", .Value = static_cast<i64>(SurfaceType::Character)},
    }};
    return Options;
}

const core::TypeDescriptor& SurfaceMaterialParams::DescribeType() {
    static const core::TypeDescriptor Desc = core::TypeBuilder<SurfaceMaterialParams>(
                                                 "SurfaceMaterialParams",
                                                 "Physical friction, bounce, tire grip, and audio/VFX surface tags"
    )
                                                 .Field(
                                                     "friction",
                                                     "Friction",
                                                     &SurfaceMaterialParams::Friction,
                                                     core::FieldFlags::Default,
                                                     "Coulomb friction coefficient (>= 0)"
                                                 )
                                                 .Field(
                                                     "restitution",
                                                     "Restitution",
                                                     &SurfaceMaterialParams::Restitution,
                                                     core::FieldFlags::Default,
                                                     "Elastic bounce restitution [0..1]"
                                                 )
                                                 .Field(
                                                     "rolling_resistance",
                                                     "RollingResistance",
                                                     &SurfaceMaterialParams::RollingResistance,
                                                     core::FieldFlags::Default,
                                                     "Wheel rolling drag factor"
                                                 )
                                                 .Field(
                                                     "tire_grip_multiplier",
                                                     "TireGripMultiplier",
                                                     &SurfaceMaterialParams::TireGripMultiplier,
                                                     core::FieldFlags::Default,
                                                     "Lateral and longitudinal tire grip scale"
                                                 )
                                                 .Field(
                                                     "audio_tag",
                                                     "AudioTag",
                                                     &SurfaceMaterialParams::AudioTag,
                                                     core::FieldFlags::Default,
                                                     "SoundCue routing tag for M11 spatial audio"
                                                 )
                                                 .Field(
                                                     "vfx_tag",
                                                     "VfxTag",
                                                     &SurfaceMaterialParams::VfxTag,
                                                     core::FieldFlags::Default,
                                                     "Particle and decal routing tag for M15 VFX"
                                                 )
                                                 .Build();
    return Desc;
}

SurfaceMaterialTable::SurfaceMaterialTable() {
    ResetDefaults();
}

void SurfaceMaterialTable::ResetDefaults() {
    Entries[static_cast<usize>(SurfaceType::Default)] = {
        .Friction = 0.65f,
        .Restitution = 0.15f,
        .RollingResistance = 0.015f,
        .TireGripMultiplier = 1.0f,
        .AudioTag = "surface.default",
        .VfxTag = "vfx.dust_light",
    };
    Entries[static_cast<usize>(SurfaceType::Asphalt)] = {
        .Friction = 0.90f,
        .Restitution = 0.10f,
        .RollingResistance = 0.012f,
        .TireGripMultiplier = 1.05f,
        .AudioTag = "surface.asphalt",
        .VfxTag = "vfx.tire_smoke",
    };
    Entries[static_cast<usize>(SurfaceType::Concrete)] = {
        .Friction = 0.85f,
        .Restitution = 0.12f,
        .RollingResistance = 0.013f,
        .TireGripMultiplier = 1.0f,
        .AudioTag = "surface.concrete",
        .VfxTag = "vfx.tire_smoke",
    };
    Entries[static_cast<usize>(SurfaceType::Dirt)] = {
        .Friction = 0.60f,
        .Restitution = 0.08f,
        .RollingResistance = 0.035f,
        .TireGripMultiplier = 0.76f,
        .AudioTag = "surface.dirt",
        .VfxTag = "vfx.dirt_spray",
    };
    Entries[static_cast<usize>(SurfaceType::Grass)] = {
        .Friction = 0.52f,
        .Restitution = 0.06f,
        .RollingResistance = 0.045f,
        .TireGripMultiplier = 0.68f,
        .AudioTag = "surface.grass",
        .VfxTag = "vfx.grass_debris",
    };
    Entries[static_cast<usize>(SurfaceType::Gravel)] = {
        .Friction = 0.58f,
        .Restitution = 0.10f,
        .RollingResistance = 0.040f,
        .TireGripMultiplier = 0.72f,
        .AudioTag = "surface.gravel",
        .VfxTag = "vfx.gravel_kick",
    };
    Entries[static_cast<usize>(SurfaceType::Sand)] = {
        .Friction = 0.48f,
        .Restitution = 0.04f,
        .RollingResistance = 0.075f,
        .TireGripMultiplier = 0.58f,
        .AudioTag = "surface.sand",
        .VfxTag = "vfx.sand_plume",
    };
    Entries[static_cast<usize>(SurfaceType::Metal)] = {
        .Friction = 0.45f,
        .Restitution = 0.30f,
        .RollingResistance = 0.010f,
        .TireGripMultiplier = 0.82f,
        .AudioTag = "surface.metal",
        .VfxTag = "vfx.sparks",
    };
    Entries[static_cast<usize>(SurfaceType::Wood)] = {
        .Friction = 0.55f,
        .Restitution = 0.22f,
        .RollingResistance = 0.020f,
        .TireGripMultiplier = 0.85f,
        .AudioTag = "surface.wood",
        .VfxTag = "vfx.splinters",
    };
    Entries[static_cast<usize>(SurfaceType::Glass)] = {
        .Friction = 0.30f,
        .Restitution = 0.35f,
        .RollingResistance = 0.010f,
        .TireGripMultiplier = 0.65f,
        .AudioTag = "surface.glass",
        .VfxTag = "vfx.glass_shards",
    };
    Entries[static_cast<usize>(SurfaceType::Water)] = {
        .Friction = 0.25f,
        .Restitution = 0.02f,
        .RollingResistance = 0.120f,
        .TireGripMultiplier = 0.45f,
        .AudioTag = "surface.water",
        .VfxTag = "vfx.water_splash",
    };
    Entries[static_cast<usize>(SurfaceType::Ice)] = {
        .Friction = 0.10f,
        .Restitution = 0.15f,
        .RollingResistance = 0.008f,
        .TireGripMultiplier = 0.22f,
        .AudioTag = "surface.ice",
        .VfxTag = "vfx.frost_mist",
    };
    Entries[static_cast<usize>(SurfaceType::Rubber)] = {
        .Friction = 0.95f,
        .Restitution = 0.55f,
        .RollingResistance = 0.025f,
        .TireGripMultiplier = 1.10f,
        .AudioTag = "surface.rubber",
        .VfxTag = "vfx.rubber_scuff",
    };
    Entries[static_cast<usize>(SurfaceType::Character)] = {
        .Friction = 0.0f,
        .Restitution = 0.0f,
        .RollingResistance = 0.0f,
        .TireGripMultiplier = 1.0f,
        .AudioTag = "surface.character",
        .VfxTag = "vfx.impact_soft",
    };
    ++Revision;
}

const SurfaceMaterialParams& SurfaceMaterialTable::Get(SurfaceType Type) const noexcept {
    const auto Index = static_cast<usize>(Type);
    if (Index >= Entries.size()) {
        return Entries[0];
    }
    return Entries[Index];
}

void SurfaceMaterialTable::Set(SurfaceType Type, SurfaceMaterialParams Params) {
    const auto Index = static_cast<usize>(Type);
    if (Index >= Entries.size()) {
        return;
    }
    Params.Friction = std::max(0.0f, Params.Friction);
    Params.Restitution = std::clamp(Params.Restitution, 0.0f, 1.0f);
    Params.RollingResistance = std::max(0.0f, Params.RollingResistance);
    Params.TireGripMultiplier = std::max(0.01f, Params.TireGripMultiplier);
    Entries[Index] = std::move(Params);
    ++Revision;
}

nlohmann::json SurfaceMaterialTable::ToJson() const {
    const core::TypeDescriptor& Desc = SurfaceMaterialParams::DescribeType();
    nlohmann::json SurfacesObj = nlohmann::json::object();
    for (u8 Index = 0; Index < static_cast<u8>(SurfaceType::Count); ++Index) {
        const auto Type = static_cast<SurfaceType>(Index);
        SurfacesObj[SurfaceTypeToString(Type)] = Desc.SerializeToJson(&Entries[Index]);
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"surfaces", std::move(SurfacesObj)},
    };
}

bool SurfaceMaterialTable::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    SurfaceMaterialTable Staged;
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    Entries = std::move(Staged.Entries);
    ++Revision;
    return true;
}

bool SurfaceMaterialTable::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "SurfaceMaterialTable JSON must be an object";
        return false;
    }
    const nlohmann::json& MapObj =
        (PatchJson.contains("surfaces") && PatchJson["surfaces"].is_object()) ? PatchJson["surfaces"] : PatchJson;

    auto Staged = Entries;
    const core::TypeDescriptor& Desc = SurfaceMaterialParams::DescribeType();
    for (auto It = MapObj.begin(); It != MapObj.end(); ++It) {
        if (It.key() == "schema_version") {
            continue;
        }
        SurfaceType Type{};
        if (!TryParseSurfaceType(It.key(), Type)) {
            OutError = std::format("unknown SurfaceType '{}'", It.key());
            return false;
        }
        if (!It.value().is_object()) {
            OutError = std::format("surface '{}' must be an object", It.key());
            return false;
        }
        SurfaceMaterialParams Candidate = Staged[static_cast<usize>(Type)];
        std::string FieldErr;
        if (!Desc.PatchFromJson(&Candidate, It.value(), FieldErr, core::FieldFlags::LiveTunable)) {
            OutError = std::format("surface '{}': {}", It.key(), FieldErr);
            return false;
        }
        Candidate.Friction = std::max(0.0f, Candidate.Friction);
        Candidate.Restitution = std::clamp(Candidate.Restitution, 0.0f, 1.0f);
        Candidate.RollingResistance = std::max(0.0f, Candidate.RollingResistance);
        Candidate.TireGripMultiplier = std::max(0.01f, Candidate.TireGripMultiplier);
        Staged[static_cast<usize>(Type)] = std::move(Candidate);
    }

    Entries = std::move(Staged);
    ++Revision;
    return true;
}

bool SurfaceMaterialTable::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("failed to read surface config '{}'", LogicalOrPhysicalPath);
        return false;
    }
    const nlohmann::json Parsed = nlohmann::json::parse(RawText, nullptr, false, true);
    if (Parsed.is_discarded()) {
        OutError = std::format("malformed JSON in '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

bool SurfaceMaterialTable::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    const std::string Formatted = core::ToCanonicalJsonText(ToJson());
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Formatted)) {
        OutError = std::format("failed to write surface config '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

nlohmann::json SurfaceMaterialTable::Inspect() const {
    nlohmann::json Out = ToJson();
    Out["revision"] = Revision;
    return Out;
}

}  // namespace plana::physics
