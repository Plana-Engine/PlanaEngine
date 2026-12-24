#pragma once

#include <algorithm>
#include <string_view>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::gameplay {
struct GameplayWriteKey;
}  // namespace plana::gameplay

namespace plana::world {

struct DrawnCamera {
    static constexpr std::string_view ResourceName = "DrawnCamera";
    using WriteKey = gameplay::GameplayWriteKey;

    EntityId Entity{};
    GlobalTransformComponent Pose{};
    ProjectionComponent Projection{};
    bool AheadOfTicks = false;

    u32 ViewCutSerial = 0;
    u32 CameraCutSerial = 0;

    GlobalTransformComponent BlendFromPose{};
    ProjectionComponent BlendFromProjection{};
    f64 BlendElapsedSec = 0.0;
    f64 BlendDurationSec = 0.0;
    u64 Frame = 0;

    [[nodiscard]] bool IsBlending() const noexcept {
        return BlendElapsedSec < BlendDurationSec;
    }
};

template <typename SourceType>
[[nodiscard]] GlobalTransformComponent BlendBetweenTicks(
    const SourceType& Source,
    const FrameTime& Time,
    EntityId Entity,
    const GlobalTransformComponent& Current
) {
    if (!(Time.InterpolationAlpha < 1.0) || Time.LatestTick == 0u) {
        return Current;
    }
    const auto* Previous = Source.template TryGet<PreviousGlobalTransformRuntimeComponent>(Entity);
    if (Previous == nullptr || Previous->Tick != Time.LatestTick - 1u ||
        Previous->TeleportSerial != Current.TeleportSerial) {
        return Current;
    }
    if (const auto* Camera = Source.template TryGet<CameraComponent>(Entity);
        Camera != nullptr && Camera->CutSerial != Previous->CameraCutSerial) {
        return Current;
    }
    const f64 Alpha = std::max(Time.InterpolationAlpha, 0.0);
    GlobalTransformComponent Drawn = Current;
    Drawn.Position = Previous->Position.Translated(Current.Position.OffsetFrom(Previous->Position) * Alpha);
    Drawn.Rotation = core::SlerpShortest(Previous->Rotation, Current.Rotation, static_cast<f32>(Alpha));
    Drawn.Scale = glm::mix(Previous->Scale, Current.Scale, static_cast<f32>(Alpha));
    return Drawn;
}

template <typename SourceType>
[[nodiscard]] GlobalTransformComponent ResolveDrawTransform(
    const SourceType& Source,
    const FrameTime& Time,
    const DrawnCamera* Camera,
    EntityId Entity,
    const GlobalTransformComponent& Current,
    u32 Depth = 0u
) {
    if (Camera == nullptr || !Camera->AheadOfTicks) {
        return BlendBetweenTicks(Source, Time, Entity, Current);
    }
    if (Entity == Camera->Entity) {
        return Camera->Pose;
    }
    const GlobalTransformComponent Blended = BlendBetweenTicks(Source, Time, Entity, Current);
    const auto* ChildOf = Source.template TryGet<ChildOfComponent>(Entity);
    if (ChildOf == nullptr || Depth >= World::MaxTransformParentDepth) {
        return Blended;
    }
    const EntityId Parent = Source.Resolve(ChildOf->Parent);
    const auto* ParentTick = Source.template TryGet<GlobalTransformComponent>(Parent);
    if (ParentTick == nullptr || Parent == Entity) {
        return Blended;
    }
    const GlobalTransformComponent ParentDrawn =
        ResolveDrawTransform(Source, Time, Camera, Parent, *ParentTick, Depth + 1u);
    const GlobalTransformComponent ParentBlended = BlendBetweenTicks(Source, Time, Parent, *ParentTick);
    if (ParentDrawn.Position == ParentBlended.Position && ParentDrawn.Rotation == ParentBlended.Rotation) {
        return Blended;
    }
    const core::Quat ToParent = glm::inverse(ParentBlended.Rotation);
    const core::Vec3 Offset = ToParent * core::Vec3{Blended.Position.OffsetFrom(ParentBlended.Position)};
    GlobalTransformComponent Drawn = Blended;
    Drawn.Position = ParentDrawn.Position.Translated(ParentDrawn.Rotation * Offset);
    Drawn.Rotation = glm::normalize(ParentDrawn.Rotation * ToParent * Blended.Rotation);
    return Drawn;
}

}  // namespace plana::world
