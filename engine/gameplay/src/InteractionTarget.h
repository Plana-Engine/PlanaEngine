#pragma once

#include <optional>

#include "plana/core/Math.h"
#include "plana/gameplay/Interaction.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"

namespace plana::gameplay {

struct InteractorBody {
    world::EntityId Entity;
    const InteractorComponent& Settings;
    const world::GlobalTransformComponent& Transform;
};

struct InteractionTarget {
    world::EntityId Entity;
    const InteractableComponent& Settings;
    const world::GlobalTransformComponent& Transform;
    // Null when the target has no enabled collider: its position then stands for its whole shape.
    const physics::ColliderComponent* Collider = nullptr;

    [[nodiscard]] core::WorldPosition64 CenterPoint() const noexcept;
    [[nodiscard]] core::WorldPosition64 ClosestPointTo(const core::WorldPosition64& From) const noexcept;
};

template <typename WorldView>
[[nodiscard]] std::optional<InteractionTarget> FindEnabledTarget(const WorldView& World, world::EntityId Entity) {
    const auto* Settings = World.template TryGet<InteractableComponent>(Entity);
    const auto* Transform = World.template TryGet<world::GlobalTransformComponent>(Entity);
    if (Settings == nullptr || !Settings->Enabled || Transform == nullptr) {
        return std::nullopt;
    }
    const auto* Collider = World.template TryGet<physics::ColliderComponent>(Entity);
    return InteractionTarget{
        .Entity = Entity,
        .Settings = *Settings,
        .Transform = *Transform,
        .Collider = Collider != nullptr && Collider->Enabled ? Collider : nullptr,
    };
}

[[nodiscard]] f64 AllowedReachM(const InteractorBody& Interactor, const InteractableComponent& Interactable) noexcept;

[[nodiscard]] f64 DistanceToTargetM(const InteractorBody& Interactor, const InteractionTarget& Target) noexcept;

[[nodiscard]] bool HasLineOfSight(
    const physics::PhysicsWorld& Physics,
    const InteractorBody& Interactor,
    const InteractionTarget& Target
);

}  // namespace plana::gameplay
