#pragma once

// Where an entity is drawn this frame, between the fixed ticks (render interpolation, ARCHITECTURE 3.5): the systems
// of the Extract stage that place things for drawing share these, so every drawn pose blends the same way.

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

// The active camera as this frame draws it: written only by gameplay.drawn_camera, first in the Extract stage (a
// rig's look turned ahead of the ticks, a free-fly camera where it is, any other camera blended between ticks), read
// by the systems after it.
struct DrawnCamera {
    static constexpr std::string_view ResourceName = "DrawnCamera";
    // Only gameplay.drawn_camera writes it (AGENTS.md rule `write-owner`).
    using WriteKey = gameplay::GameplayWriteKey;

    // Invalid without an active camera.
    EntityId Entity{};
    GlobalTransformComponent Pose{};
    // Pose is not the camera's blend between ticks (a rig's look turned ahead of the ticks): its ChildOf descendants
    // hang on it as drawn (ResolveDrawTransform).
    bool AheadOfTicks = false;
};

// Entity's GlobalTransform blended from where it was when the latest tick started (GlobalTransformRuntimeComponent) by
// FrameTime::InterpolationAlpha, so a screen faster than the tick rate moves evenly. The tick pose as is when the
// frame shows the latest tick, when the entity has no record from right before that tick (spawned by it, restored
// world), or when it jumped (TeleportSerial) or its camera cut (CutSerial) during the tick.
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
    const auto* Previous = Source.template TryGet<GlobalTransformRuntimeComponent>(Entity);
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

// The pose Entity is drawn at: its blend between ticks (BlendBetweenTicks), hung on its ChildOf parent as the parent is
// drawn. A child keeps the pose it has relative to its parent, so a camera drawn ahead of the ticks (Camera, when
// AheadOfTicks) carries every descendant with it. Camera may be null (no drawn camera yet).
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
