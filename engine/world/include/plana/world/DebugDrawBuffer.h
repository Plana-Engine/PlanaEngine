#pragma once

#include <span>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {
class TypeDescriptor;
}  // namespace plana::core

namespace plana::world {

// Which debug lines are drawn (DevTools View > Show, tuning_patch "debug_draw"): a World tuning resource
// (world::TuningResource, content/config/debug_draw.json). Each module's Extract system reads its own switches and
// fills the DebugDrawBuffer: physics.debug_draw, anim.skeleton_debug_draw, character.locomotion_debug_draw,
// gameplay.player_start_debug_draw, and the extraction itself for the origin axes. DevTools turns PlayerStarts on when
// it opens (an editor shows where players start, until the scene plays); a game run without DevTools draws none of
// them.
struct DebugDrawParams {
    static constexpr std::string_view TuningName = "debug_draw";

    bool WorldOriginAxes = false;
    bool PhysicsColliders = false;
    bool PhysicsContacts = false;
    bool PhysicsVelocities = false;
    bool PhysicsConstraints = false;
    bool HumanoidSkeleton = false;
    bool Locomotion = false;
    bool PlayerStarts = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DebugLineCommand {
    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
    bool DepthTest = true;
    // 0 = persistent until Clear(), >= 1 = decrements after each EndFrame().
    u32 RemainingFrames = 1;
};

// GPU-independent debug primitive stream owned by plana::world so simulation subsystems (Physics,
// AI, Agent) can emit WorldPosition64 debug geometry without referencing plana::render.
class DebugDrawBuffer {
public:
    // Every World owns one (World::GetDebugDraw); a system reaches it by declaring DebugDrawBuffer in its view's
    // Writes<> as an engine service (plana/world/EngineService.h).
    static constexpr std::string_view ServiceName = "DebugDraw";

    void AddLine(
        const core::WorldPosition64& Start,
        const core::WorldPosition64& End,
        const core::Vec4& Color = core::Vec4{1.0f, 1.0f, 1.0f, 1.0f},
        bool DepthTest = true,
        u32 DurationFrames = 1
    );

    void AddWireBox(
        const core::WorldPosition64& Center,
        const core::Vec3& HalfExtents,
        const core::Quat& Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        const core::Vec4& Color = core::Vec4{0.2f, 0.95f, 0.35f, 1.0f},
        bool DepthTest = true,
        u32 DurationFrames = 1
    );

    void AddWireSphere(
        const core::WorldPosition64& Center,
        f32 Radius,
        const core::Vec4& Color = core::Vec4{0.25f, 0.75f, 1.0f, 1.0f},
        u32 Segments = 16,
        bool DepthTest = true,
        u32 DurationFrames = 1
    );

    // A capsule standing along Rotation's up: a ring and a dome at each end, joined by eight lines.
    // CylinderHalfHeight leaves the round ends out, like physics' capsules.
    void AddWireCapsule(
        const core::WorldPosition64& Center,
        f32 Radius,
        f32 CylinderHalfHeight,
        const core::Quat& Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        const core::Vec4& Color = core::Vec4{0.25f, 0.75f, 1.0f, 1.0f},
        bool DepthTest = true,
        u32 DurationFrames = 1
    );

    // A line from Start to End with four head strokes around it, so it reads as an arrow from every side.
    void AddArrow(
        const core::WorldPosition64& Start,
        const core::WorldPosition64& End,
        f32 HeadLength,
        const core::Vec4& Color = core::Vec4{1.0f, 1.0f, 1.0f, 1.0f},
        bool DepthTest = true,
        u32 DurationFrames = 1
    );

    void AddWorldAxes(
        const core::WorldPosition64& Origin,
        f32 AxisLength = 1.0f,
        bool DepthTest = true,
        u32 DurationFrames = 1
    );

    // Where the frame being extracted is seen from (render_extract.view sets it first in the Extract stage): debug
    // systems leave out what is too far from it to read.
    void SetViewOrigin(const core::WorldPosition64& Origin) noexcept {
        ViewOrigin = Origin;
    }
    [[nodiscard]] const core::WorldPosition64& GetViewOrigin() const noexcept {
        return ViewOrigin;
    }

    // Ages transient primitives after the extraction (render_extract.extract) and removes expired entries.
    void EndFrame();

    void Clear() noexcept;

    [[nodiscard]] std::span<const DebugLineCommand> GetLines() const noexcept {
        return Lines;
    }
    [[nodiscard]] usize GetLineCount() const noexcept {
        return Lines.size();
    }

    [[nodiscard]] core::Json Inspect() const;

private:
    std::vector<DebugLineCommand> Lines;
    u64 TotalLinesSubmitted = 0;
    core::WorldPosition64 ViewOrigin{};
};

}  // namespace plana::world
