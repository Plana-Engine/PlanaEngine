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

// Where the entity was one tick ago, or null when the frame shows the latest tick itself.
template <typename SourceType>
[[nodiscard]] const PreviousGlobalTransformRuntimeComponent* TryGetTickBefore(
    const SourceType& Source,
    const FrameTime& Time,
    EntityId Entity
) {
    if (!(Time.InterpolationAlpha < 1.0) || Time.LatestTick == 0u) {
        return nullptr;
    }
    const auto* Previous = Source.template TryGet<PreviousGlobalTransformRuntimeComponent>(Entity);
    return Previous != nullptr && Previous->Tick == Time.LatestTick - 1u ? Previous : nullptr;
}

// Where a hidden entity waited was never drawn, so it appears at its place without sliding there.
template <typename SourceType>
[[nodiscard]] bool AppearedSince(
    const PreviousGlobalTransformRuntimeComponent* Previous,
    const SourceType& Source,
    EntityId Entity
) {
    return Previous != nullptr && !Previous->Shown && IsShown(Source, Entity);
}

template <typename SourceType>
[[nodiscard]] GlobalTransformComponent BlendFrom(
    const PreviousGlobalTransformRuntimeComponent* Previous,
    const SourceType& Source,
    const FrameTime& Time,
    EntityId Entity,
    const GlobalTransformComponent& Current
) {
    if (Previous == nullptr || Previous->TeleportSerial != Current.TeleportSerial) {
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
[[nodiscard]] GlobalTransformComponent BlendBetweenTicks(
    const SourceType& Source,
    const FrameTime& Time,
    EntityId Entity,
    const GlobalTransformComponent& Current
) {
    return BlendFrom(TryGetTickBefore(Source, Time, Entity), Source, Time, Entity, Current);
}

// Child moved along when its parent is drawn at To instead of From.
[[nodiscard]] inline GlobalTransformComponent MoveWithParent(
    const GlobalTransformComponent& Child,
    const GlobalTransformComponent& From,
    const GlobalTransformComponent& To
) {
    if (From.Position == To.Position && From.Rotation == To.Rotation) {
        return Child;
    }
    const core::Quat ToParent = glm::inverse(From.Rotation);
    const core::Vec3 Offset = ToParent * core::Vec3{Child.Position.OffsetFrom(From.Position)};
    GlobalTransformComponent Drawn = Child;
    Drawn.Position = To.Position.Translated(To.Rotation * Offset);
    Drawn.Rotation = glm::normalize(To.Rotation * ToParent * Child.Rotation);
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
    const bool FollowsCamera = Camera != nullptr && Camera->AheadOfTicks;
    if (FollowsCamera && Entity == Camera->Entity) {
        return Camera->Pose;
    }
    const auto* Previous = TryGetTickBefore(Source, Time, Entity);
    const bool Appeared = AppearedSince(Previous, Source, Entity);
    const GlobalTransformComponent Blended = Appeared ? Current : BlendFrom(Previous, Source, Time, Entity, Current);
    if (!FollowsCamera && !Appeared) {
        return Blended;
    }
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
    return MoveWithParent(
        Blended,
        Appeared ? *ParentTick : BlendBetweenTicks(Source, Time, Parent, *ParentTick),
        ParentDrawn
    );
}

}  // namespace plana::world
