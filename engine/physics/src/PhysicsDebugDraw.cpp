// PhysicsWorld::EmitDebugDraw: collider wireframes, contacts, characters and ragdolls as debug lines.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <format>
#include <limits>
#include <map>
#include <mutex>
#include <string>
#include <string_view>
#include <tuple>

#include "PhysicsWorldInternal.h"
#include "PhysicsWriteKey.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Assert.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

namespace {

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
    const f64 MaxDistanceSquared = Settings.MaxDistance * Settings.MaxDistance;

    if (Settings.DrawColliders || Settings.DrawVelocities) {
        std::vector<world::EntityId> Entities;
        TargetWorld.Each<ColliderComponent>([&](world::EntityId Entity, const ColliderComponent&) {
            Entities.push_back(Entity);
        });
        std::ranges::sort(Entities);
        for (const world::EntityId Entity : Entities) {
            if (const auto BodyIt = Sim.BodiesByEntity.find(Entity);
                BodyIt != Sim.BodiesByEntity.end() && BodyIt->second.Owner != BodyOwnerKind::StandaloneCollider) {
                continue;
            }
            const auto* Transform = TargetWorld.TryGet<world::TransformComponent>(Entity);
            const auto* Collider = TargetWorld.TryGet<ColliderComponent>(Entity);
            if (Transform == nullptr || Collider == nullptr || !Collider->Enabled) {
                continue;
            }
            if (Transform->Position.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
                continue;
            }

            const auto* RigidBody = TargetWorld.TryGet<RigidBodyComponent>(Entity);
            if (RigidBody != nullptr && !RigidBody->Enabled) {
                continue;
            }

            const core::Vec3 AbsoluteScale = glm::max(glm::abs(Transform->Scale), core::Vec3{0.001f});
            const core::WorldPosition64 ShapeCenter =
                Transform->Position.Translated(Transform->Rotation * (Collider->LocalOffsetM * AbsoluteScale));
            const core::Quat ShapeRotation = glm::normalize(Transform->Rotation * Collider->LocalRotation);

            if (Settings.DrawColliders) {
                core::Vec4 WireColor{0.25f, 0.90f, 0.45f, 1.0f};
                if (TargetWorld.TryGet<SensorComponent>(Entity) != nullptr) {
                    WireColor = core::Vec4{0.95f, 0.78f, 0.20f, 1.0f};
                } else if (RigidBody != nullptr && RigidBody->MotionKind == BodyMotionKind::Dynamic) {
                    WireColor = core::Vec4{0.20f, 0.80f, 1.0f, 1.0f};
                } else if (RigidBody != nullptr && RigidBody->MotionKind == BodyMotionKind::Kinematic) {
                    WireColor = core::Vec4{0.88f, 0.40f, 1.0f, 1.0f};
                }

                switch (Collider->Shape) {
                    case ColliderShapeKind::Sphere: {
                        const f32 MaxS = std::max({AbsoluteScale.x, AbsoluteScale.y, AbsoluteScale.z});
                        OutDebugDraw.AddWireSphere(ShapeCenter, Collider->RadiusM * MaxS, WireColor, 16, true, 1);
                        break;
                    }
                    case ColliderShapeKind::Capsule:
                    case ColliderShapeKind::Cylinder: {
                        const f32 Rad = Collider->RadiusM * std::max(AbsoluteScale.x, AbsoluteScale.z);
                        const f32 HalfH = Collider->HalfHeightM * AbsoluteScale.y;
                        if (Collider->Shape == ColliderShapeKind::Capsule) {
                            OutDebugDraw.AddWireCapsule(ShapeCenter, Rad, HalfH, ShapeRotation, WireColor);
                            break;
                        }
                        const core::Vec3 UpAxis = ShapeRotation * core::Axis::Up;
                        const core::Vec3 RightAxis = ShapeRotation * core::Axis::Right;
                        const core::Vec3 ForwardAxis = ShapeRotation * core::Axis::Forward;
                        const core::WorldPosition64 Top = ShapeCenter.Translated(UpAxis * HalfH);
                        const core::WorldPosition64 Bot = ShapeCenter.Translated(-UpAxis * HalfH);
                        DrawWireCircle(OutDebugDraw, Top, RightAxis, ForwardAxis, Rad, WireColor, 14);
                        DrawWireCircle(OutDebugDraw, Bot, RightAxis, ForwardAxis, Rad, WireColor, 14);
                        OutDebugDraw
                            .AddLine(Top.Translated(RightAxis * Rad), Bot.Translated(RightAxis * Rad), WireColor);
                        OutDebugDraw
                            .AddLine(Top.Translated(-RightAxis * Rad), Bot.Translated(-RightAxis * Rad), WireColor);
                        OutDebugDraw
                            .AddLine(Top.Translated(ForwardAxis * Rad), Bot.Translated(ForwardAxis * Rad), WireColor);
                        OutDebugDraw
                            .AddLine(Top.Translated(-ForwardAxis * Rad), Bot.Translated(-ForwardAxis * Rad), WireColor);
                        break;
                    }
                    case ColliderShapeKind::Box:
                    case ColliderShapeKind::ConvexHull:
                    case ColliderShapeKind::StaticTriangleMesh: {
                        OutDebugDraw.AddWireBox(
                            ShapeCenter,
                            Collider->HalfExtentsM * AbsoluteScale,
                            ShapeRotation,
                            WireColor,
                            true,
                            1
                        );
                        break;
                    }
                }
            }

            const auto* BodyRun = TargetWorld.TryGet<RigidBodyRuntimeComponent>(Entity);
            if (Settings.DrawVelocities && BodyRun != nullptr &&
                glm::dot(BodyRun->LinearVelocityMps, BodyRun->LinearVelocityMps) > 0.01f) {
                OutDebugDraw.AddLine(
                    ShapeCenter,
                    ShapeCenter.Translated(BodyRun->LinearVelocityMps * 0.25f),
                    core::Vec4{1.0f, 0.35f, 0.20f, 1.0f},
                    true,
                    1
                );
            }
        }
    }

    if (Settings.DrawContacts) {
        for (const CollisionMessage& Ev : Sim.LastContacts) {
            if (Ev.ContactPoint.DistanceSquaredTo(ViewOrigin) > MaxDistanceSquared) {
                continue;
            }
            OutDebugDraw.AddWireSphere(Ev.ContactPoint, 0.06f, core::Vec4{1.0f, 0.15f, 0.15f, 1.0f}, 8, false, 1);
            OutDebugDraw.AddLine(
                Ev.ContactPoint,
                Ev.ContactPoint.Translated(Ev.WorldNormal * 0.35f),
                core::Vec4{1.0f, 0.90f, 0.15f, 1.0f},
                false,
                1
            );
        }
    }

    EmitCharacterDebugDraw(Sim, TargetWorld, OutDebugDraw, ViewOrigin, Settings);
    EmitRagdollDebugDraw(Sim, TargetWorld, OutDebugDraw, ViewOrigin, Settings);
}

}  // namespace plana::physics
