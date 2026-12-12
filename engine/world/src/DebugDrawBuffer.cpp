#include "plana/world/DebugDrawBuffer.h"

#include <algorithm>
#include <array>
#include <cmath>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"

namespace plana::world {

const core::TypeDescriptor& DebugDrawParams::DescribeType() {
    using Self = DebugDrawParams;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>("DebugDrawParams", "Which debug lines the viewport draws")
            .Field(
                "WorldOriginAxes",
                &Self::WorldOriginAxes,
                core::FieldFlags::Default,
                "RGB axes at the world origin (0,0,0)"
            )
            .Field("PhysicsColliders", &Self::PhysicsColliders, core::FieldFlags::Default, "Jolt collider wireframes")
            .Field(
                "PhysicsContacts",
                &Self::PhysicsContacts,
                core::FieldFlags::Default,
                "Jolt collision contact points and normals"
            )
            .Field(
                "PhysicsVelocities",
                &Self::PhysicsVelocities,
                core::FieldFlags::Default,
                "Linear velocity vectors of dynamic bodies and characters"
            )
            .Field(
                "PhysicsConstraints",
                &Self::PhysicsConstraints,
                core::FieldFlags::Default,
                "Physics constraint wireframes"
            )
            .Field(
                "HumanoidSkeleton",
                &Self::HumanoidSkeleton,
                core::FieldFlags::Default,
                "Humanoid skeleton joints, bone sockets and foot IK probes"
            )
            .Field(
                "Locomotion",
                &Self::Locomotion,
                core::FieldFlags::Default,
                "Each character's move input, predicted and playing motion matching paths, body offset from the "
                "capsule, pinned feet and foot IK targets"
            )
            .Field(
                "PlayerStarts",
                &Self::PlayerStarts,
                core::FieldFlags::Default,
                "Each PlayerStart as the capsule of a character starting there (character tuning's default profile) "
                "and an arrow toward its facing"
            )
            .Build();
    return Descriptor;
}

void DebugDrawBuffer::AddLine(
    const core::WorldPosition64& Start,
    const core::WorldPosition64& End,
    const core::Vec4& Color,
    bool DepthTest,
    u32 DurationFrames
) {
    Lines.push_back(
        DebugLineCommand{
            .Start = Start,
            .End = End,
            .Color = Color,
            .DepthTest = DepthTest,
            .RemainingFrames = DurationFrames,
        }
    );
    ++TotalLinesSubmitted;
}

void DebugDrawBuffer::AddWireBox(
    const core::WorldPosition64& Center,
    const core::Vec3& HalfExtents,
    const core::Quat& Rotation,
    const core::Vec4& Color,
    bool DepthTest,
    u32 DurationFrames
) {
    const std::array<core::Vec3, 8> LocalCorners = {{
        {-HalfExtents.x, -HalfExtents.y, -HalfExtents.z},
        {HalfExtents.x, -HalfExtents.y, -HalfExtents.z},
        {HalfExtents.x, HalfExtents.y, -HalfExtents.z},
        {-HalfExtents.x, HalfExtents.y, -HalfExtents.z},
        {-HalfExtents.x, -HalfExtents.y, HalfExtents.z},
        {HalfExtents.x, -HalfExtents.y, HalfExtents.z},
        {HalfExtents.x, HalfExtents.y, HalfExtents.z},
        {-HalfExtents.x, HalfExtents.y, HalfExtents.z},
    }};

    std::array<core::WorldPosition64, 8> WorldCorners{};
    for (usize Index = 0; Index < 8; ++Index) {
        const core::Vec3 Rotated = Rotation * LocalCorners[Index];
        WorldCorners[Index] = Center.Translated(Rotated);
    }

    static constexpr std::array<std::pair<usize, usize>, 12> Edges = {{
        {0, 1},
        {1, 2},
        {2, 3},
        {3, 0},
        {4, 5},
        {5, 6},
        {6, 7},
        {7, 4},
        {0, 4},
        {1, 5},
        {2, 6},
        {3, 7},
    }};

    for (const auto& [EdgeStart, EdgeEnd] : Edges) {
        AddLine(WorldCorners[EdgeStart], WorldCorners[EdgeEnd], Color, DepthTest, DurationFrames);
    }
}

void DebugDrawBuffer::AddWireSphere(
    const core::WorldPosition64& Center,
    f32 Radius,
    const core::Vec4& Color,
    u32 Segments,
    bool DepthTest,
    u32 DurationFrames
) {
    const u32 ClampedSegments = std::clamp<u32>(Segments, 6u, 64u);
    const f32 TwoPi = glm::two_pi<f32>();

    for (u32 Step = 0; Step < ClampedSegments; ++Step) {
        const f32 Angle0 = TwoPi * (static_cast<f32>(Step) / static_cast<f32>(ClampedSegments));
        const f32 Angle1 = TwoPi * (static_cast<f32>(Step + 1) / static_cast<f32>(ClampedSegments));
        const f32 Cos0 = std::cos(Angle0) * Radius;
        const f32 Sin0 = std::sin(Angle0) * Radius;
        const f32 Cos1 = std::cos(Angle1) * Radius;
        const f32 Sin1 = std::sin(Angle1) * Radius;

        // XY, XZ, YZ rings
        AddLine(
            Center.Translated(core::Vec3{Cos0, Sin0, 0.0f}),
            Center.Translated(core::Vec3{Cos1, Sin1, 0.0f}),
            Color,
            DepthTest,
            DurationFrames
        );
        AddLine(
            Center.Translated(core::Vec3{Cos0, 0.0f, Sin0}),
            Center.Translated(core::Vec3{Cos1, 0.0f, Sin1}),
            Color,
            DepthTest,
            DurationFrames
        );
        AddLine(
            Center.Translated(core::Vec3{0.0f, Cos0, Sin0}),
            Center.Translated(core::Vec3{0.0f, Cos1, Sin1}),
            Color,
            DepthTest,
            DurationFrames
        );
    }
}

void DebugDrawBuffer::AddWireCapsule(
    const core::WorldPosition64& Center,
    f32 Radius,
    f32 CylinderHalfHeight,
    const core::Quat& Rotation,
    const core::Vec4& Color,
    bool DepthTest,
    u32 DurationFrames
) {
    constexpr u32 RingSegments = 32;
    // Lines along the capsule around it: eight, so from any side two of them run close to its outline.
    constexpr u32 SideCount = 8;
    const auto AngleAt = [](u32 Step, u32 StepCount) {
        return glm::two_pi<f32>() * static_cast<f32>(Step) / static_cast<f32>(StepCount);
    };
    const auto SideAt = [&Rotation](f32 Angle) {
        return Rotation * (core::Axis::Right * std::cos(Angle) + core::Axis::Forward * std::sin(Angle));
    };
    const core::Vec3 Up = Rotation * core::Axis::Up;
    const auto Add = [&](const core::Vec3& From, const core::Vec3& To) {
        AddLine(Center.Translated(From), Center.Translated(To), Color, DepthTest, DurationFrames);
    };
    for (const core::Vec3& Outward : {Up, -Up}) {
        const core::Vec3 End = Outward * CylinderHalfHeight;
        for (u32 Step = 0; Step < RingSegments; ++Step) {
            Add(End + SideAt(AngleAt(Step, RingSegments)) * Radius,
                End + SideAt(AngleAt(Step + 1, RingSegments)) * Radius);
        }
        // Quarter circles from the ring to the pole.
        for (u32 SideIndex = 0; SideIndex < SideCount; ++SideIndex) {
            const core::Vec3 Side = SideAt(AngleAt(SideIndex, SideCount));
            const auto PointAt = [&](u32 Step) {
                const f32 Angle = AngleAt(Step, RingSegments);
                return End + (Side * std::cos(Angle) + Outward * std::sin(Angle)) * Radius;
            };
            for (u32 Step = 0; Step < RingSegments / 4; ++Step) {
                Add(PointAt(Step), PointAt(Step + 1));
            }
        }
    }
    for (u32 SideIndex = 0; SideIndex < SideCount; ++SideIndex) {
        const core::Vec3 Side = SideAt(AngleAt(SideIndex, SideCount)) * Radius;
        Add(Side - Up * CylinderHalfHeight, Side + Up * CylinderHalfHeight);
    }
}

void DebugDrawBuffer::AddArrow(
    const core::WorldPosition64& Start,
    const core::WorldPosition64& End,
    f32 HeadLength,
    const core::Vec4& Color,
    bool DepthTest,
    u32 DurationFrames
) {
    AddLine(Start, End, Color, DepthTest, DurationFrames);
    const core::Vec3 Shaft = static_cast<core::Vec3>(End.OffsetFrom(Start));
    if (glm::length(Shaft) <= 1e-6f) {
        return;
    }
    const core::Vec3 Direction = glm::normalize(Shaft);
    const core::Vec3 Helper = std::abs(Direction.y) > 0.99f ? core::Axis::Right : core::Axis::Up;
    const core::Vec3 Side = glm::normalize(glm::cross(Direction, Helper)) * (HeadLength * 0.4f);
    const core::Vec3 Above = glm::cross(Side, Direction);
    const core::WorldPosition64 HeadBase = End.Translated(-Direction * HeadLength);
    for (const core::Vec3& Stroke : {Side, Above, -Side, -Above}) {
        AddLine(End, HeadBase.Translated(Stroke), Color, DepthTest, DurationFrames);
    }
}

void DebugDrawBuffer::AddWorldAxes(
    const core::WorldPosition64& Origin,
    f32 AxisLength,
    bool DepthTest,
    u32 DurationFrames
) {
    AddLine(
        Origin,
        Origin.Translated(core::Vec3{AxisLength, 0.0f, 0.0f}),
        core::Vec4{0.98f, 0.25f, 0.25f, 1.0f},
        DepthTest,
        DurationFrames
    );
    AddLine(
        Origin,
        Origin.Translated(core::Vec3{0.0f, AxisLength, 0.0f}),
        core::Vec4{0.25f, 0.95f, 0.35f, 1.0f},
        DepthTest,
        DurationFrames
    );
    AddLine(
        Origin,
        Origin.Translated(core::Vec3{0.0f, 0.0f, AxisLength}),
        core::Vec4{0.30f, 0.55f, 0.98f, 1.0f},
        DepthTest,
        DurationFrames
    );
}

void DebugDrawBuffer::EndFrame() {
    usize WriteIndex = 0;
    for (usize ReadIndex = 0; ReadIndex < Lines.size(); ++ReadIndex) {
        DebugLineCommand& Command = Lines[ReadIndex];
        if (Command.RemainingFrames == 0) {
            // Persistent primitive.
            if (WriteIndex != ReadIndex) {
                Lines[WriteIndex] = Command;
            }
            ++WriteIndex;
        } else if (Command.RemainingFrames > 1) {
            --Command.RemainingFrames;
            if (WriteIndex != ReadIndex) {
                Lines[WriteIndex] = Command;
            }
            ++WriteIndex;
        }
    }
    Lines.resize(WriteIndex);
}

void DebugDrawBuffer::Clear() noexcept {
    Lines.clear();
}

core::Json DebugDrawBuffer::Inspect() const {
    return core::Json{
        {"subsystem", "plana::world::DebugDrawBuffer"},
        {"active_line_count", Lines.size()},
        {"total_lines_submitted", TotalLinesSubmitted},
    };
}

}  // namespace plana::world
