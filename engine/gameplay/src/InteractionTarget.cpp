#include "InteractionTarget.h"

#include <algorithm>
#include <array>

#include "plana/physics/PhysicsTypes.h"

namespace plana::gameplay {

namespace {

[[nodiscard]] bool RayReachesPoint(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& Origin,
    const core::WorldPosition64& Point,
    world::EntityId Interactor,
    world::EntityId Target
) {
    constexpr f64 ClearanceM = 1.0e-3;
    const core::DVec3 Delta = Point.OffsetFrom(Origin);
    const f64 LengthM = glm::length(Delta);
    if (LengthM <= ClearanceM) {
        return true;
    }
    const std::array Ignored{Interactor, Target};
    const physics::RaycastHit Blocker = Physics.RaycastClosest({
        .Origin = Origin,
        .Direction = core::Vec3{Delta / LengthM},
        .MaxDistance = LengthM - ClearanceM,
        .Filter = {.IgnoreSensors = true, .IgnoreEntities = Ignored},
    });
    return !Blocker.Hit;
}

}  // namespace

core::WorldPosition64 InteractionTarget::CenterPoint() const noexcept {
    return Collider != nullptr ? Transform.TransformPoint(Collider->LocalOffsetM) : Transform.Position;
}

core::WorldPosition64 InteractionTarget::ClosestPointTo(const core::WorldPosition64& From) const {
    return Physics.FindClosestPoint(Entity, From).value_or(Transform.Position);
}

f64 AllowedReachM(const InteractorBody& Interactor, const InteractableComponent& Interactable) noexcept {
    return static_cast<f64>(std::min(Interactor.Settings.ReachM, Interactable.MaxDistanceM));
}

f64 DistanceToTargetM(const InteractorBody& Interactor, const InteractionTarget& Target) {
    const core::WorldPosition64& From = Interactor.Transform.Position;
    return Target.ClosestPointTo(From).DistanceTo(From);
}

bool HasLineOfSight(
    const physics::PhysicsWorld& Physics,
    const InteractorBody& Interactor,
    const InteractionTarget& Target
) {
    const core::WorldPosition64 Eye = Interactor.Transform.TransformPoint(Interactor.Settings.ProbeOffsetM);
    return RayReachesPoint(Physics, Eye, Target.ClosestPointTo(Eye), Interactor.Entity, Target.Entity) ||
        RayReachesPoint(Physics, Eye, Target.CenterPoint(), Interactor.Entity, Target.Entity);
}

}  // namespace plana::gameplay
