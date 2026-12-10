#pragma once

#include <array>
#include <span>
#include <string>
#include <string_view>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::physics {

// Shared physical material tag: plana::physics reads each surface's friction, restitution and character traction;
// planned audio (footsteps) and VFX (decals) select by the same tag.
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
    f32 TractionScale = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class SurfaceMaterialTable {
public:
    SurfaceMaterialTable();

    void ResetDefaults();

    [[nodiscard]] const SurfaceMaterialParams& Get(SurfaceType Type) const noexcept;

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] core::Json ToJson() const;
    // Replaces every surface from the file format (`schema_version` / `surfaces`).
    [[nodiscard]] core::Result<void> FromJson(const core::Json& RootJson);
    // Patches surfaces: a JSON object of surface name -> fields, never the file format.
    [[nodiscard]] core::Result<void> PatchFromJson(const core::Json& SurfacePatch);

    // A missing file is NotFound, a failed write IoFailed, anything else InvalidData.
    [[nodiscard]] core::Result<void> LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath
    );
    [[nodiscard]] core::Result<void> SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath
    ) const;

    [[nodiscard]] core::Json Inspect() const;

private:
    std::array<SurfaceMaterialParams, static_cast<usize>(SurfaceType::Count)> Entries{};
    u64 Revision = 1;
};

}  // namespace plana::physics
