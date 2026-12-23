// PhysicsWorld::EmitDebugDraw: collider wireframes, contacts, characters and ragdolls as debug lines.

#include <algorithm>
#include <cmath>
#include <vector>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

namespace {

// As many sides as the built-in round meshes have, so the lines lie on them.
constexpr u32 RoundColliderSegments = 32;

void DrawWireCircle(
    world::DebugDrawBuffer& OutDebug,
    const core::WorldPosition64& Center,
    const core::Vec3& AxisA,
    const core::Vec3& AxisB,
    f32 Radius,
    const core::Vec4& Color,
    u32 Segments = 16
) {
    constexpr f32 TwoPi = glm::two_pi<f32>();
    for (u32 Index = 0; Index < Segments; ++Index) {
        const f32 Angle0 = TwoPi * static_cast<f32>(Index) / static_cast<f32>(Segments);
        const f32 Angle1 = TwoPi * static_cast<f32>(Index + 1u) / static_cast<f32>(Segments);
        const core::Vec3 Offset0 = (AxisA * std::cos(Angle0) + AxisB * std::sin(Angle0)) * Radius;
        const core::Vec3 Offset1 = (AxisA * std::cos(Angle1) + AxisB * std::sin(Angle1)) * Radius;
        OutDebug.AddLine(Center.Translated(Offset0), Center.Translated(Offset1), Color, true, 1);
    }
}

void DrawWireCylinder(
    world::DebugDrawBuffer& OutDebug,
    const core::WorldPosition64& Center,
    const core::Quat& Rotation,
    f32 Radius,
    f32 HalfHeight,
    const core::Vec4& Color
) {
    const core::Vec3 Up = Rotation * core::Axis::Up;
    const core::Vec3 Right = Rotation * core::Axis::Right;
    const core::Vec3 Forward = Rotation * core::Axis::Forward;
    const core::WorldPosition64 Top = Center.Translated(Up * HalfHeight);
    const core::WorldPosition64 Bottom = Center.Translated(-Up * HalfHeight);
    DrawWireCircle(OutDebug, Top, Right, Forward, Radius, Color, RoundColliderSegments);
    DrawWireCircle(OutDebug, Bottom, Right, Forward, Radius, Color, RoundColliderSegments);
    constexpr u32 SideCount = 8;
    for (u32 Index = 0; Index < SideCount; ++Index) {
        const f32 AngleRad = glm::two_pi<f32>() * static_cast<f32>(Index) / static_cast<f32>(SideCount);
        const core::Vec3 Side = (Right * std::cos(AngleRad) + Forward * std::sin(AngleRad)) * Radius;
        OutDebug.AddLine(Top.Translated(Side), Bottom.Translated(Side), Color);
    }
}

struct PlacedCollider {
    core::Vec3 Scale{1.0f};
    core::WorldPosition64 Center;
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

[[nodiscard]] PlacedCollider PlaceCollider(
    const world::TransformComponent& Transform,
    const ColliderComponent& Collider
) {
    const core::Vec3 Scale = glm::max(glm::abs(Transform.Scale), core::Vec3{0.001f});
    return PlacedCollider{
        .Scale = Scale,
        .Center = Transform.Position.Translated(Transform.Rotation * (Collider.LocalOffsetM * Scale)),
        .Rotation = glm::normalize(Transform.Rotation * Collider.LocalRotation),
    };
}

[[nodiscard]] core::Vec4 ColliderColor(bool IsSensor, const RigidBodyComponent* RigidBody) {
    if (IsSensor) {
        return core::Vec4{0.95f, 0.78f, 0.20f, 1.0f};
    }
    switch (RigidBody != nullptr ? RigidBody->MotionKind : BodyMotionKind::Static) {
        case BodyMotionKind::Dynamic:
            return core::Vec4{0.20f, 0.80f, 1.0f, 1.0f};
        case BodyMotionKind::Kinematic:
            return core::Vec4{0.88f, 0.40f, 1.0f, 1.0f};
        case BodyMotionKind::Static:
            break;
    }
    return core::Vec4{0.25f, 0.90f, 0.45f, 1.0f};
}

void DrawHullEdges(
    world::DebugDrawBuffer& OutDebug,
    const JPH::ConvexHullShape& Hull,
    const JPH::TransformedShape& Placed,
    const core::Vec4& Color
) {
    const core::WorldPosition64 Center = FromJoltRVec3(Placed.mShapePositionCOM);
    const core::Quat Rotation = FromJoltQuat(Placed.mShapeRotation);
    const auto Corner = [&](JPH::uint Index) {
        return Center.Translated(Rotation * FromJoltVec3(Hull.GetPoint(Index)));
    };
    std::vector<JPH::uint> Face;
    for (JPH::uint FaceIndex = 0; FaceIndex < Hull.GetNumFaces(); ++FaceIndex) {
        Face.resize(Hull.GetNumVerticesInFace(FaceIndex));
        const JPH::uint Count = Hull.GetFaceVertices(FaceIndex, static_cast<JPH::uint>(Face.size()), Face.data());
        for (JPH::uint Index = 0; Index < Count; ++Index) {
            const JPH::uint From = Face[Index];
            const JPH::uint To = Face[(Index + 1u) % Count];
            // The two faces beside an edge list it in opposite directions, so this draws it once.
            if (From < To) {
                OutDebug.AddLine(Corner(From), Corner(To), Color);
            }
        }
    }
}

void DrawShapeBounds(world::DebugDrawBuffer& OutDebug, const JPH::TransformedShape& Placed, const core::Vec4& Color) {
    const JPH::AABox Bounds = Placed.mShape->GetLocalBounds();
    const core::Quat Rotation = FromJoltQuat(Placed.mShapeRotation);
    OutDebug.AddWireBox(
        FromJoltRVec3(Placed.mShapePositionCOM).Translated(Rotation * FromJoltVec3(Bounds.GetCenter())),
        FromJoltVec3(Bounds.GetExtent()),
        Rotation,
        Color,
        true,
        1
    );
}

// A collider made from a mesh, as Jolt holds it: a convex hull by its edges, a triangle mesh (too many lines) or the
// box that stands in for a mesh that did not load by its bounds.
void DrawMeshCollider(
    world::DebugDrawBuffer& OutDebug,
    const JoltSimulationState& Sim,
    world::EntityId Entity,
    const core::Vec4& Color
) {
    const auto Body = Sim.BodiesByEntity.find(Entity);
    if (Body == Sim.BodiesByEntity.end()) {
        return;
    }
    const JPH::TransformedShape Shape = Sim.JoltSystem.GetBodyInterface().GetTransformedShape(Body->second.BodyId);
    if (Shape.mShape == nullptr) {
        return;
    }
    // The collider's own offset and rotation wrap the shape; Jolt resolves them here.
    JPH::AllHitCollisionCollector<JPH::TransformedShapeCollector> Leaves;
    Shape.CollectTransformedShapes(Shape.GetWorldSpaceBounds(), Leaves);
    for (const JPH::TransformedShape& Leaf : Leaves.mHits) {
        if (Leaf.mShape->GetSubType() == JPH::EShapeSubType::ConvexHull) {
            DrawHullEdges(OutDebug, static_cast<const JPH::ConvexHullShape&>(*Leaf.mShape), Leaf, Color);
        } else {
            DrawShapeBounds(OutDebug, Leaf, Color);
        }
    }
}

void DrawCollider(
    world::DebugDrawBuffer& OutDebug,
    const JoltSimulationState& Sim,
    world::EntityId Entity,
    const ColliderComponent& Collider,
    const PlacedCollider& Placed,
    const core::Vec4& Color
) {
    const core::Vec3& Scale = Placed.Scale;
    const f32 RoundRadius = Collider.RadiusM * std::max(Scale.x, Scale.z);
    const f32 HalfHeight = Collider.HalfHeightM * Scale.y;
    switch (Collider.Shape) {
        case ColliderShapeKind::Sphere:
            OutDebug.AddWireSphere(
                Placed.Center,
                Collider.RadiusM * std::max({Scale.x, Scale.y, Scale.z}),
                Color,
                RoundColliderSegments,
                true,
                1
            );
            return;
        case ColliderShapeKind::Capsule:
            OutDebug.AddWireCapsule(Placed.Center, RoundRadius, HalfHeight, Placed.Rotation, Color);
            return;
        case ColliderShapeKind::Cylinder:
            DrawWireCylinder(OutDebug, Placed.Center, Placed.Rotation, RoundRadius, HalfHeight, Color);
            return;
        case ColliderShapeKind::Box:
            OutDebug.AddWireBox(Placed.Center, Collider.HalfExtentsM * Scale, Placed.Rotation, Color, true, 1);
            return;
        case ColliderShapeKind::ConvexHull:
        case ColliderShapeKind::StaticTriangleMesh:
            DrawMeshCollider(OutDebug, Sim, Entity, Color);
            return;
    }
}

void DrawVelocity(
    world::DebugDrawBuffer& OutDebug,
    const core::WorldPosition64& Start,
    const RigidBodyRuntimeComponent& BodyRun
) {
    if (glm::dot(BodyRun.LinearVelocityMps, BodyRun.LinearVelocityMps) > 0.01f) {
        const core::WorldPosition64 End = Start.Translated(BodyRun.LinearVelocityMps * 0.25f);
        OutDebug.AddLine(Start, End, core::Vec4{1.0f, 0.35f, 0.20f, 1.0f}, true, 1);
    }
}

void DrawContact(world::DebugDrawBuffer& OutDebug, const CollisionMessage& Contact) {
    OutDebug.AddWireSphere(Contact.ContactPoint, 0.06f, core::Vec4{1.0f, 0.15f, 0.15f, 1.0f}, 8, false, 1);
    OutDebug.AddLine(
        Contact.ContactPoint,
        Contact.ContactPoint.Translated(Contact.WorldNormal * 0.35f),
        core::Vec4{1.0f, 0.90f, 0.15f, 1.0f},
        false,
        1
    );
}

[[nodiscard]] std::vector<world::EntityId> ListColliders(
    const JoltSimulationState& Sim,
    const PhysicsDebugDrawWorld& TargetWorld
) {
    std::vector<world::EntityId> Entities;
    TargetWorld.Each<ColliderComponent>([&](world::EntityId Entity, const ColliderComponent& Collider) {
        const auto Body = Sim.BodiesByEntity.find(Entity);
        const bool OwnedByCharacter =
            Body != Sim.BodiesByEntity.end() && Body->second.Owner != BodyOwnerKind::StandaloneCollider;
        if (Collider.Enabled && !OwnedByCharacter) {
            Entities.push_back(Entity);
        }
    });
    std::ranges::sort(Entities);
    return Entities;
}

}  // namespace

void PhysicsWorld::EmitDebugDraw(
    PhysicsDebugDrawWorld TargetWorld,
    world::DebugDrawBuffer& OutDebugDraw,
    const core::WorldPosition64& ViewOrigin,
    const PhysicsDebugDrawSettings& Settings
) const {
    if (!IsInitialized()) {
        return;
    }
    const JoltSimulationState& Sim = *Impl->Sim;
    const auto IsNear = [&](const core::WorldPosition64& Position) {
        return Position.DistanceSquaredTo(ViewOrigin) <= Settings.MaxDistance * Settings.MaxDistance;
    };

    if (Settings.DrawColliders || Settings.DrawVelocities) {
        for (const world::EntityId Entity : ListColliders(Sim, TargetWorld)) {
            const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
            const auto* Collider = TargetWorld.TryGet<ColliderComponent>(Entity);
            const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
            if (Transform == nullptr || Collider == nullptr || !IsNear(Transform->Position) ||
                (RigidBody != nullptr && !RigidBody->Enabled)) {
                continue;
            }
            const PlacedCollider Placed = PlaceCollider(*Transform, *Collider);
            if (Settings.DrawColliders) {
                const bool IsSensor = TargetWorld.TryGet<SensorComponent>(Entity) != nullptr;
                DrawCollider(OutDebugDraw, Sim, Entity, *Collider, Placed, ColliderColor(IsSensor, RigidBody));
            }
            if (const auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity);
                Settings.DrawVelocities && BodyRun != nullptr) {
                DrawVelocity(OutDebugDraw, Placed.Center, *BodyRun);
            }
        }
    }
    if (Settings.DrawContacts) {
        for (const CollisionMessage& Contact : Sim.LastContacts) {
            if (IsNear(Contact.ContactPoint)) {
                DrawContact(OutDebugDraw, Contact);
            }
        }
    }
    EmitCharacterDebugDraw(Sim, TargetWorld, OutDebugDraw, ViewOrigin, Settings);
    EmitRagdollDebugDraw(Sim, TargetWorld, OutDebugDraw, ViewOrigin, Settings);
}

}  // namespace plana::physics
