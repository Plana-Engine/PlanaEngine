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

struct DebugDrawParams {
    static constexpr std::string_view TuningName = "debug_draw";

    bool WorldOriginAxes = false;
    bool PhysicsColliders = false;
    bool PhysicsContacts = false;
    bool PhysicsVelocities = false;
    bool HumanoidSkeleton = false;
    bool Locomotion = false;
    bool PlayerStarts = false;
    bool Cameras = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DebugLineCommand {
    // A line with this many frames stays until DebugDrawBuffer::Clear.
    static constexpr u32 UntilCleared = 0;

    core::WorldPosition64 Start{};
    core::WorldPosition64 End{};
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
    bool DepthTest = true;
    u32 RemainingFrames = 1;
};

class DebugDrawBuffer {
public:
    static constexpr std::string_view ServiceName = "DebugDraw";
    static constexpr bool OutsideSimulation = true;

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

    void AddWireCapsule(
        const core::WorldPosition64& Center,
        f32 Radius,
        f32 CylinderHalfHeight,
        const core::Quat& Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        const core::Vec4& Color = core::Vec4{0.25f, 0.75f, 1.0f, 1.0f},
        bool DepthTest = true,
        u32 DurationFrames = 1
    );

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

    void SetViewOrigin(const core::WorldPosition64& Origin) noexcept {
        ViewOrigin = Origin;
    }
    [[nodiscard]] const core::WorldPosition64& GetViewOrigin() const noexcept {
        return ViewOrigin;
    }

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
