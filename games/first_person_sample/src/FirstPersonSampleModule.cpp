#include "plana/games/first_person_sample/FirstPersonSampleModule.h"

#include <algorithm>
#include <array>
#include <format>
#include <nlohmann/json.hpp>
#include <span>
#include <utility>
#include <vector>

#include "plana/asset/BuiltinPrimitives.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/runtime/CameraRigSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::first_person_sample {

namespace {

constexpr std::string_view FireAction = "primary_action";

// A ball to create after the launcher loop (entities cannot be created while iterating).
struct PendingShot {
    world::EntityRef Launcher{};
    core::WorldPosition64 Position{};
    core::Vec3 VelocityMps{};
    f32 RadiusM = 0.0f;
    f32 MassKg = 0.0f;
    f32 LifetimeSec = 0.0f;
    u32 ShotNumber = 0;
};

// Live balls of one launcher, for the MaxLiveProjectiles limit.
struct LauncherBalls {
    world::EntityId Launcher{};
    u32 LiveCount = 0;
    world::EntityId Oldest{};
    u32 OldestShotNumber = 0;
};

// Ages every ball, queues the expired ones for removal and returns the live balls per launcher.
[[nodiscard]] std::vector<LauncherBalls> AgeProjectiles(world::World& WorldRef, f32 DeltaSec) {
    std::vector<LauncherBalls> Balls;
    WorldRef.EachDeterministic<ProjectileComponent>([&](world::EntityId Entity, ProjectileComponent& Projectile) {
        if (Projectile.RemainingLifetimeSec <= 0.0f) {
            return;  // Already queued for removal.
        }
        Projectile.RemainingLifetimeSec = std::max(0.0f, Projectile.RemainingLifetimeSec - DeltaSec);
        if (Projectile.RemainingLifetimeSec <= 0.0f) {
            WorldRef.QueueDestroyEntity(Entity);
            return;
        }
        const world::EntityId Launcher = WorldRef.Resolve(Projectile.Launcher);
        auto Found = std::ranges::find(Balls, Launcher, &LauncherBalls::Launcher);
        if (Found == Balls.end()) {
            Balls.push_back(LauncherBalls{.Launcher = Launcher});
            Found = std::prev(Balls.end());
        }
        ++Found->LiveCount;
        if (!Found->Oldest.IsValid() || Projectile.ShotNumber < Found->OldestShotNumber) {
            Found->Oldest = Entity;
            Found->OldestShotNumber = Projectile.ShotNumber;
        }
    });
    return Balls;
}

// True when the camera rides on a character the local player controls, so it may read the local input.
[[nodiscard]] bool IsLocalPlayerCamera(world::World& WorldRef, const runtime::FirstPersonCameraComponent& Camera) {
    const world::EntityId Character = WorldRef.Resolve(Camera.Target);
    if (!Character.IsValid()) {
        return false;
    }
    const auto* Controller = WorldRef.TryGet<physics::CharacterControllerComponent>(Character);
    return Controller != nullptr && Controller->Enabled && Controller->PlayerControlled;
}

void SpawnBall(world::World& WorldRef, const PendingShot& Shot) {
    const world::EntityId Ball = WorldRef.CreateEntity(std::format("Projectile{}", Shot.ShotNumber));
    const f32 DiameterM = Shot.RadiusM * 2.0f;

    world::TransformComponent Transform{};
    Transform.Position = Shot.Position;
    Transform.Scale = core::Vec3{DiameterM, DiameterM, DiameterM};
    WorldRef.AddOrReplace<world::TransformComponent>(Ball, Transform);

    world::StaticMeshComponent Mesh{};
    Mesh.MeshAssetPath = std::string(asset::BuiltinSphereMeshPath);
    Mesh.TintColor = core::Vec4{0.95f, 0.78f, 0.2f, 1.0f};
    WorldRef.AddOrReplace<world::StaticMeshComponent>(Ball, std::move(Mesh));

    // The sphere primitive has diameter 1, so radius 0.5 scaled by the Transform matches the mesh.
    physics::ColliderComponent Collider{};
    Collider.Shape = physics::ColliderShapeKind::Sphere;
    Collider.Radius = 0.5f;
    WorldRef.AddOrReplace<physics::ColliderComponent>(Ball, Collider);

    physics::RigidBodyComponent Body{};
    Body.MotionKind = physics::BodyMotionKind::Dynamic;
    Body.Layer = physics::PhysicsLayer::DynamicProp;
    Body.MassKg = Shot.MassKg;
    Body.LinearDamping = 0.02f;
    Body.ContinuousCollisionDetection = true;
    Body.LinearVelocity = Shot.VelocityMps;
    WorldRef.AddOrReplace<physics::RigidBodyComponent>(Ball, Body);

    ProjectileComponent Projectile{};
    Projectile.Launcher = Shot.Launcher;
    Projectile.RemainingLifetimeSec = Shot.LifetimeSec;
    Projectile.ShotNumber = Shot.ShotNumber;
    WorldRef.AddOrReplace<ProjectileComponent>(Ball, Projectile);
}

// Removes expired balls, then fires a ball from every ready launcher whose player pressed the fire action.
void FireProjectiles(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& Step) {
    if (Context.ActiveWorld == nullptr) {
        return;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const auto DeltaSec = static_cast<f32>(Step.DeltaSec);
    std::vector<LauncherBalls> Balls = AgeProjectiles(WorldRef, DeltaSec);
    const bool FirePressed = Step.ResolvedInput->WasActionPressed(FireAction);

    std::vector<PendingShot> Shots;
    WorldRef
        .EachDeterministic<ProjectileLauncherComponent, runtime::FirstPersonCameraComponent, world::TransformComponent>(
            [&](world::EntityId LauncherEntity,
                ProjectileLauncherComponent& Launcher,
                const runtime::FirstPersonCameraComponent& Camera,
                const world::TransformComponent& CameraTransform) {
                Launcher.CooldownRemainingSec = std::max(0.0f, Launcher.CooldownRemainingSec - DeltaSec);
                if (!Launcher.Enabled || !Camera.Enabled || !FirePressed || Launcher.CooldownRemainingSec > 0.0f ||
                    !IsLocalPlayerCamera(WorldRef, Camera)) {
                    return;
                }
                const auto Live = std::ranges::find(Balls, LauncherEntity, &LauncherBalls::Launcher);
                if (Live != Balls.end() && Launcher.MaxLiveProjectiles > 0u &&
                    Live->LiveCount >= Launcher.MaxLiveProjectiles) {
                    if (auto* Oldest = WorldRef.TryGet<ProjectileComponent>(Live->Oldest)) {
                        Oldest->RemainingLifetimeSec = 0.0f;
                    }
                    WorldRef.QueueDestroyEntity(Live->Oldest);
                }

                ++Launcher.ShotsFired;
                Launcher.CooldownRemainingSec = Launcher.FireIntervalSec;
                Context.Particles.Burst(Launcher.MuzzleFlash);
                const core::Vec3 Forward = CameraTransform.GetForward();
                Shots.push_back(
                    PendingShot{
                        .Launcher = world::EntityRef{.Id = WorldRef.GetUuid(LauncherEntity), .Entity = LauncherEntity},
                        .Position = CameraTransform.Position.Translated(Forward * Launcher.MuzzleDistanceM),
                        .VelocityMps = Forward * Launcher.LaunchSpeedMps,
                        .RadiusM = std::max(0.01f, Launcher.ProjectileRadiusM),
                        .MassKg = std::max(0.01f, Launcher.ProjectileMassKg),
                        .LifetimeSec = std::max(0.01f, Launcher.ProjectileLifetimeSec),
                        .ShotNumber = Launcher.ShotsFired,
                    }
                );
            }
        );

    for (const PendingShot& Shot : Shots) {
        SpawnBall(WorldRef, Shot);
    }
}

// Records the first body each ball touched in the physics step that just ran.
void RecordProjectileHits(gameplay::GameModuleContext& Context, const gameplay::GameStepInfo& /*Step*/) {
    if (Context.ActiveWorld == nullptr || !Context.Physics.IsValid()) {
        return;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    for (const physics::CollisionContactEvent& Contact : Context.Physics.GetLastStepContacts()) {
        if (Contact.IsTriggerOverlap) {
            continue;
        }
        const std::array<std::pair<world::EntityId, world::EntityId>, 2> BallOtherPairs{{
            {Contact.EntityA, Contact.EntityB},
            {Contact.EntityB, Contact.EntityA},
        }};
        for (const auto& [BallEntity, OtherEntity] : BallOtherPairs) {
            auto* Projectile = WorldRef.TryGet<ProjectileComponent>(BallEntity);
            if (Projectile == nullptr || Projectile->FirstHit.Id.IsValid() || !OtherEntity.IsValid() ||
                !WorldRef.IsAlive(OtherEntity)) {
                continue;
            }
            Projectile->FirstHit = world::EntityRef{.Id = WorldRef.GetUuid(OtherEntity), .Entity = OtherEntity};
            // The contact normal points from EntityA to EntityB: the debris flies back out of the other body.
            const core::Vec3 AwayFromSurface =
                (BallEntity == Contact.EntityA) ? -Contact.WorldNormal : Contact.WorldNormal;
            const world::EntityId LauncherEntity = WorldRef.Resolve(Projectile->Launcher);
            if (const auto* Launcher = WorldRef.TryGet<ProjectileLauncherComponent>(LauncherEntity)) {
                Context.Particles.Play(Launcher->ImpactEffectPath, Contact.ContactPoint, AwayFromSurface);
            }
        }
    }
}

[[nodiscard]] nlohmann::json PositionToJson(const core::WorldPosition64& Position) {
    return nlohmann::json::array({Position.X, Position.Y, Position.Z});
}

}  // namespace

const core::TypeDescriptor& ProjectileLauncherComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ProjectileLauncherComponent>(
            "ProjectileLauncher",
            "First-person sample ball launcher on a FirstPersonCamera entity: fires physical balls along the view "
            "on the primary_action input."
        )
            .Field("Enabled", &ProjectileLauncherComponent::Enabled)
            .Field("LaunchSpeedMps", &ProjectileLauncherComponent::LaunchSpeedMps)
            .Field("ProjectileRadiusM", &ProjectileLauncherComponent::ProjectileRadiusM)
            .Field("ProjectileMassKg", &ProjectileLauncherComponent::ProjectileMassKg)
            .Field("ProjectileLifetimeSec", &ProjectileLauncherComponent::ProjectileLifetimeSec)
            .Field("FireIntervalSec", &ProjectileLauncherComponent::FireIntervalSec)
            .Field("MuzzleDistanceM", &ProjectileLauncherComponent::MuzzleDistanceM)
            .Field("MaxLiveProjectiles", &ProjectileLauncherComponent::MaxLiveProjectiles)
            .Field("MuzzleFlash", &ProjectileLauncherComponent::MuzzleFlash)
            .Field("ImpactEffectPath", &ProjectileLauncherComponent::ImpactEffectPath)
            .Field("CooldownRemainingSec", &ProjectileLauncherComponent::CooldownRemainingSec, TelemetryFlags)
            .Field("ShotsFired", &ProjectileLauncherComponent::ShotsFired, TelemetryFlags)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ProjectileComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ProjectileComponent>(
            "Projectile",
            "First-person sample ball fired by a ProjectileLauncher; removed when its lifetime runs out."
        )
            .Field("Launcher", &ProjectileComponent::Launcher)
            .Field("RemainingLifetimeSec", &ProjectileComponent::RemainingLifetimeSec)
            .Field("ShotNumber", &ProjectileComponent::ShotNumber)
            .Field("FirstHit", &ProjectileComponent::FirstHit, TelemetryFlags)
            .Build();
    return Descriptor;
}

void FirstPersonSampleModule::OnRegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ProjectileLauncherComponent>();
    TargetWorld.RegisterComponent<ProjectileComponent>();
}

bool FirstPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) {
    // PrePhysics, before the physics sync: a ball created this tick gets its body in the same physics step.
    gameplay::GameSystemDescription Fire{};
    Fire.Name = "first_person_sample.fire_projectiles";
    Fire.Stage = gameplay::GameSystemStage::PrePhysics;
    Fire.Before = {"physics.sync_from_world"};
    Fire.Reads = {"FirstPersonCamera", "CharacterController"};
    Fire.Writes = {"ProjectileLauncher", "Projectile", "Name", "Transform", "StaticMesh", "Collider", "RigidBody"};
    Fire.Run = FireProjectiles;
    if (!Systems.Add(std::move(Fire), OutError)) {
        return false;
    }

    // PostPhysics: reads the contacts of the physics step that just ran.
    gameplay::GameSystemDescription Hits{};
    Hits.Name = "first_person_sample.projectile_hits";
    Hits.Stage = gameplay::GameSystemStage::PostPhysics;
    Hits.Reads = {"ProjectileLauncher"};
    Hits.Writes = {"Projectile"};
    Hits.Run = RecordProjectileHits;
    return Systems.Add(std::move(Hits), OutError);
}

nlohmann::json FirstPersonSampleModule::Inspect(const gameplay::GameModuleContext& Context) const {
    nlohmann::json Json = nlohmann::json::object();
    if (Context.ActiveWorld == nullptr) {
        return Json;
    }
    world::World& WorldRef = *Context.ActiveWorld;
    const auto NameOf = [&WorldRef](world::EntityId Entity) {
        const world::NameComponent* EntityName =
            Entity.IsValid() && WorldRef.IsAlive(Entity) ? WorldRef.TryGet<world::NameComponent>(Entity) : nullptr;
        return EntityName != nullptr ? EntityName->Name : std::string{};
    };

    nlohmann::json Launchers = nlohmann::json::array();
    WorldRef.EachDeterministic<ProjectileLauncherComponent>([&](world::EntityId Entity,
                                                                const ProjectileLauncherComponent& Launcher) {
        Launchers.push_back({
            {"name", NameOf(Entity)},
            {"enabled", Launcher.Enabled},
            {"shots_fired", Launcher.ShotsFired},
            {"cooldown_remaining_sec", Launcher.CooldownRemainingSec},
        });
    });

    nlohmann::json Projectiles = nlohmann::json::array();
    WorldRef.EachDeterministic<ProjectileComponent, world::TransformComponent>(
        [&](world::EntityId Entity, const ProjectileComponent& Projectile, const world::TransformComponent& Transform) {
            if (Projectile.RemainingLifetimeSec <= 0.0f) {
                return;
            }
            Projectiles.push_back({
                {"name", NameOf(Entity)},
                {"launcher", NameOf(Projectile.Launcher.Entity)},
                {"position", PositionToJson(Transform.Position)},
                {"remaining_lifetime_sec", Projectile.RemainingLifetimeSec},
                {"first_hit", NameOf(Projectile.FirstHit.Entity)},
            });
        }
    );

    Json["launchers"] = std::move(Launchers);
    Json["projectiles"] = std::move(Projectiles);
    return Json;
}

}  // namespace plana::games::first_person_sample
