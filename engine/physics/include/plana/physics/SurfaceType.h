#pragma once

#include <array>
#include <nlohmann/json_fwd.hpp>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::physics {

// Shared physical material tag consumed across plana::physics (friction/restitution/tire grip),
// plana::audio (collision/footstep/skid SoundCue selection, planned), and plana::render/VFX (decals, planned).
// Names in files and JSON are the enumerator names (core::EnumName / core::EnumFromName).
enum class SurfaceType : u8 {
    Default = 0,
    Asphalt = 1,
    Concrete = 2,
    Dirt = 3,
    Grass = 4,
    Gravel = 5,
    Sand = 6,
    Metal = 7,
    Wood = 8,
    Glass = 9,
    Water = 10,
    Ice = 11,
    Rubber = 12,
    Character = 13,
    Count = 14,
};

struct SurfaceMaterialParams {
    f32 Friction = 0.65f;
    f32 Restitution = 0.15f;
    f32 RollingResistance = 0.015f;
    f32 TireGripMultiplier = 1.0f;
    std::string AudioTag = "surface.default";
    std::string VfxTag = "vfx.dust_light";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class SurfaceMaterialTable {
public:
    SurfaceMaterialTable();

    void ResetDefaults();

    [[nodiscard]] const SurfaceMaterialParams& Get(SurfaceType Type) const noexcept;
    void Set(SurfaceType Type, SurfaceMaterialParams Params);

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] nlohmann::json ToJson() const;
    // Replaces every surface from the file format (`schema_version` / `surfaces`).
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    // Patches surfaces: a JSON object of surface name -> fields, never the file format.
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& SurfacePatch, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
    [[nodiscard]] bool SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    ) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::array<SurfaceMaterialParams, static_cast<usize>(SurfaceType::Count)> Entries{};
    u64 Revision = 1;
};

}  // namespace plana::physics
