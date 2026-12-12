#pragma once

#include <string_view>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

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

// Friction, bounce and character ground traction of one surface.
struct SurfaceMaterialParams {
    f32 Friction = 0.65f;
    f32 Restitution = 0.15f;
    f32 TractionScale = 1.0f;
};

// Every surface's physical material (tuning resource "surface_materials", `content/config/surface_materials.json`):
// one field per SurfaceType. physics.sync_from_world reads it; games read it through their view.
struct SurfaceMaterialsTuningParams {
    static constexpr std::string_view TuningName = "surface_materials";

    SurfaceMaterialParams Default{.Friction = 0.65f, .Restitution = 0.15f, .TractionScale = 1.0f};
    SurfaceMaterialParams Asphalt{.Friction = 0.9f, .Restitution = 0.1f, .TractionScale = 1.05f};
    SurfaceMaterialParams Concrete{.Friction = 0.85f, .Restitution = 0.12f, .TractionScale = 1.0f};
    SurfaceMaterialParams Dirt{.Friction = 0.6f, .Restitution = 0.08f, .TractionScale = 0.76f};
    SurfaceMaterialParams Grass{.Friction = 0.52f, .Restitution = 0.06f, .TractionScale = 0.68f};
    SurfaceMaterialParams Gravel{.Friction = 0.58f, .Restitution = 0.1f, .TractionScale = 0.72f};
    SurfaceMaterialParams Sand{.Friction = 0.48f, .Restitution = 0.04f, .TractionScale = 0.58f};
    SurfaceMaterialParams Metal{.Friction = 0.45f, .Restitution = 0.3f, .TractionScale = 0.82f};
    SurfaceMaterialParams Wood{.Friction = 0.55f, .Restitution = 0.22f, .TractionScale = 0.85f};
    SurfaceMaterialParams Glass{.Friction = 0.3f, .Restitution = 0.35f, .TractionScale = 0.65f};
    SurfaceMaterialParams Water{.Friction = 0.25f, .Restitution = 0.02f, .TractionScale = 0.45f};
    SurfaceMaterialParams Ice{.Friction = 0.1f, .Restitution = 0.15f, .TractionScale = 0.22f};
    SurfaceMaterialParams Rubber{.Friction = 0.95f, .Restitution = 0.55f, .TractionScale = 1.1f};
    SurfaceMaterialParams Character{.Friction = 0.0f, .Restitution = 0.0f, .TractionScale = 1.0f};

    [[nodiscard]] const SurfaceMaterialParams& Get(SurfaceType Type) const noexcept;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::physics
