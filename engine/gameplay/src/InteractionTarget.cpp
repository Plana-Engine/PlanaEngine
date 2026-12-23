#include "InteractionTarget.h"

#include <algorithm>
#include <array>

#include "plana/physics/PhysicsTypes.h"

namespace plana::gameplay {

namespace {

// Pulls a point that lies further than RadiusM from Center back onto that distance.
template <typename VectorType>
[[nodiscard]] VectorType ClampToRadius(const VectorType& Point, const VectorType& Center, f32 RadiusM) noexcept {
    const VectorType FromCenter = Point - Center;
    const f32 DistanceM = glm::length(FromCenter);
    return DistanceM <= std::max(RadiusM, 1.0e-6f) ? Point : Center + (FromCenter * (RadiusM / DistanceM));
}

[[nodiscard]] core::Vec3 ClosestPointInShape(
    const physics::ColliderComponent& Collider,
    const core::Vec3& Scale,
    const core::Vec3& Point
) noexcept {
    const f32 HorizontalScale = std::max(Scale.x, Scale.z);
    const f32 HalfHeightM = Collider.HalfHeightM * Scale.y;
    const f32 HeightM = std::clamp(Point.y, -HalfHeightM, HalfHeightM);
    switch (Collider.Shape) {
        case physics::ColliderShapeKind::Box:
        case physics::ColliderShapeKind::ConvexHull:
        case physics::ColliderShapeKind::StaticTriangleMesh: {
            const core::Vec3 HalfExtentsM = Collider.HalfExtentsM * Scale;
            return glm::clamp(Point, -HalfExtentsM, HalfExtentsM);
        }
        case physics::ColliderShapeKind::Sphere:
            return ClampToRadius(Point, core::Vec3{0.0f}, Collider.RadiusM * std::max(HorizontalScale, Scale.y));
        case physics::ColliderShapeKind::Capsule:
            return ClampToRadius(Point, core::Vec3{0.0f, HeightM, 0.0f}, Collider.RadiusM * HorizontalScale);
        case physics::ColliderShapeKind::Cylinder: {
            const core::Vec2 Horizontal =
                ClampToRadius(core::Vec2{Point.x, Point.z}, core::Vec2{0.0f}, Collider.RadiusM * HorizontalScale);
            return core::Vec3{Horizontal.x, HeightM, Horizontal.y};
        }
    }
    return Point;
}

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

core::WorldPosition64 InteractionTarget::ClosestPointTo(const core::WorldPosition64& From) const noexcept {
    if (Collider == nullptr) {
        return Transform.Position;
    }
    const core::WorldPosition64 Center = CenterPoint();
    const core::Quat ShapeRotation = glm::normalize(Transform.Rotation * Collider->LocalRotation);
    const core::Vec3 LocalFrom = glm::inverse(ShapeRotation) * core::Vec3{From.OffsetFrom(Center)};
    const core::Vec3 LocalClosest = ClosestPointInShape(*Collider, glm::abs(Transform.Scale), LocalFrom);
    return Center.Translated(core::DVec3{ShapeRotation * LocalClosest});
}

f64 AllowedReachM(const InteractorBody& Interactor, const InteractableComponent& Interactable) noexcept {
    return static_cast<f64>(std::min(Interactor.Settings.ReachM, Interactable.MaxDistanceM));
}

f64 DistanceToTargetM(const InteractorBody& Interactor, const InteractionTarget& Target) noexcept {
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
