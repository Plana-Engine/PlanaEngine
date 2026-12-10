#include "plana/games/first_person_sample/FirstPersonSampleModule.h"

#include <algorithm>
#include <array>
#include <format>
#include <span>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameInspect.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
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

using FireWorld = gameplay::GameWorld<
    world::Reads<
        world::FixedTime,
        gameplay::PlayerInputs,
        gameplay::FirstPersonCameraComponent,
        gameplay::PlayerComponent,
        physics::CharacterControllerComponent,
        world::ChildOfComponent,
        world::TransformComponent>,
    world::Writes<ProjectileLauncherComponent, ProjectileComponent>,
    world::Sends<particles::ParticleBurstRequest>>;
using HitsWorld = gameplay::GameWorld<
    world::Reads<ProjectileLauncherComponent, physics::CollisionMessage>,
    world::Writes<ProjectileComponent>,
    world::Sends<particles::ParticlePlayRequest>>;

// Live balls of one launcher, for the MaxLiveProjectiles limit.
struct LauncherBalls {
    world::EntityId Launcher{};
    u32 LiveCount = 0;
    world::EntityId Oldest{};
    u32 OldestShotNumber = 0;
};

// Ages every ball, queues the expired ones for removal and returns the live balls per launcher.
[[nodiscard]] std::vector<LauncherBalls> AgeProjectiles(FireWorld& WorldRef, f32 DeltaSec) {
    std::vector<LauncherBalls> Balls;
    WorldRef.Each<ProjectileComponent>([&](world::EntityId Entity, ProjectileComponent& Projectile) {
        if (Projectile.RemainingLifetimeSec <= 0.0f) {
            return;  // Already queued for removal.
        }
        Projectile.RemainingLifetimeSec = std::max(0.0f, Projectile.RemainingLifetimeSec - DeltaSec);
        if (Projectile.RemainingLifetimeSec <= 0.0f) {
            WorldRef.GetCommands().Despawn(Entity);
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

// The input of the player who steers the character the camera rides on; nullptr when no player steers it.
[[nodiscard]] const platform::ResolvedInputActions* FindCameraPlayerInput(
    FireWorld& WorldRef,
    const gameplay::FirstPersonCameraComponent& Camera
) {
    const world::EntityId Character = WorldRef.Resolve(Camera.Target);
    const auto* Controller = WorldRef.TryGet<physics::CharacterControllerComponent>(Character);
    if (Controller == nullptr || !Controller->Enabled) {
        return nullptr;
    }
    const platform::ResolvedInputActions* Found = nullptr;
    WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId /*PlayerEntity*/,
                                                 const gameplay::PlayerComponent& Player) {
        if (Found == nullptr && WorldRef.Resolve(Player.Controlled) == Character) {
            Found = &WorldRef.GetResource<gameplay::PlayerInputs>().ForPlayer(Player);
        }
    });
    return Found;
}

// Queues the ball prefab with this shot's placement, size, mass, velocity and lifetime; it enters at the
// world.apply_commands sync point, before physics, so it flies this tick.
void SpawnBall(FireWorld& WorldRef, const PendingShot& Shot) {
    const f32 DiameterM = Shot.RadiusM * 2.0f;
    world::PrefabSpawnOptions Options{
        .Position = Shot.Position,
        .Scale = core::Vec3{DiameterM, DiameterM, DiameterM},
        .Name = std::format("Projectile{}", Shot.ShotNumber),
    };
    Options.SetRootField(&physics::RigidBodyComponent::MassKg, Shot.MassKg)
        .SetRootField(&physics::RigidBodyComponent::InitialLinearVelocityMps, Shot.VelocityMps)
        .SetRootComponent(
            ProjectileComponent{
                .Launcher = Shot.Launcher,
                .RemainingLifetimeSec = Shot.LifetimeSec,
                .ShotNumber = Shot.ShotNumber,
            }
        );
    (void)WorldRef.GetCommands().SpawnPrefab(prefabs::ProjectileBall(), std::move(Options));
}

// Removes expired balls, then fires a ball from every ready launcher whose player pressed the fire action.
void FireProjectiles(FireWorld& WorldRef) {
    const auto DeltaSec = static_cast<f32>(WorldRef.GetResource<world::FixedTime>().DeltaSec);
    std::vector<LauncherBalls> Balls = AgeProjectiles(WorldRef, DeltaSec);

    std::vector<PendingShot> Shots;
    WorldRef.Each<ProjectileLauncherComponent, world::ChildOfComponent>([&](world::EntityId LauncherEntity,
                                                                            ProjectileLauncherComponent& Launcher,
                                                                            const world::ChildOfComponent& Gun) {
        Launcher.CooldownRemainingSec = std::max(0.0f, Launcher.CooldownRemainingSec - DeltaSec);
        const world::EntityId CameraEntity = WorldRef.Resolve(Gun.Parent);
        const auto* Camera = WorldRef.TryGet<gameplay::FirstPersonCameraComponent>(CameraEntity);
        const auto* CameraTransform = WorldRef.TryGet<world::TransformComponent>(CameraEntity);
        if (!Launcher.Enabled || Camera == nullptr || CameraTransform == nullptr || !Camera->Enabled ||
            Launcher.CooldownRemainingSec > 0.0f) {
            return;
        }
        const platform::ResolvedInputActions* const Input = FindCameraPlayerInput(WorldRef, *Camera);
        if (Input == nullptr || !Input->WasActionPressed(FireAction)) {
            return;
        }
        const auto Live = std::ranges::find(Balls, LauncherEntity, &LauncherBalls::Launcher);
        if (Live != Balls.end() && Launcher.MaxLiveProjectiles > 0u && Live->LiveCount >= Launcher.MaxLiveProjectiles) {
            if (auto* Oldest = WorldRef.TryGet<ProjectileComponent>(Live->Oldest)) {
                Oldest->RemainingLifetimeSec = 0.0f;
            }
            WorldRef.GetCommands().Despawn(Live->Oldest);
        }

        ++Launcher.ShotsFired;
        Launcher.CooldownRemainingSec = Launcher.FireIntervalSec;
        WorldRef.SendRequest(particles::ParticleBurstRequest{.Effect = Launcher.MuzzleFlash});
        const core::Vec3 Forward = CameraTransform->GetForward();
        Shots.push_back(
            PendingShot{
                .Launcher = WorldRef.MakeRef(LauncherEntity),
                .Position = CameraTransform->Position.Translated(Forward * Launcher.MuzzleDistanceM),
                .VelocityMps = Forward * Launcher.LaunchSpeedMps,
                .RadiusM = Launcher.ProjectileRadiusM,
                .MassKg = Launcher.ProjectileMassKg,
                .LifetimeSec = Launcher.ProjectileLifetimeSec,
                .ShotNumber = Launcher.ShotsFired,
            }
        );
    });

    for (const PendingShot& Shot : Shots) {
        SpawnBall(WorldRef, Shot);
    }
}

// Records the first body each ball touched in the physics step that just ran.
void RecordProjectileHits(HitsWorld& WorldRef) {
    for (const physics::CollisionMessage& Contact : WorldRef.ReadMessages<physics::CollisionMessage>()) {
        if (Contact.IsTriggerOverlap) {
            continue;
        }
        const std::array<std::pair<world::EntityId, world::EntityId>, 2> BallOtherPairs{{
            {Contact.EntityA, Contact.EntityB},
            {Contact.EntityB, Contact.EntityA},
        }};
        for (const auto& [BallEntity, OtherEntity] : BallOtherPairs) {
            auto* Projectile = WorldRef.TryGet<ProjectileComponent>(BallEntity);
            if (Projectile == nullptr || Projectile->FirstHit.IsSet() || !OtherEntity.IsValid() ||
                !WorldRef.IsAlive(OtherEntity)) {
                continue;
            }
            Projectile->FirstHit = WorldRef.MakeRef(OtherEntity);
            // The contact normal points from EntityA to EntityB: the debris flies back out of the other body.
            const core::Vec3 AwayFromSurface =
                (BallEntity == Contact.EntityA) ? -Contact.WorldNormal : Contact.WorldNormal;
            const world::EntityId LauncherEntity = WorldRef.Resolve(Projectile->Launcher);
            if (const auto* Launcher = WorldRef.TryGet<ProjectileLauncherComponent>(LauncherEntity)) {
                WorldRef.SendRequest(
                    particles::ParticlePlayRequest{
                        .EffectPath = Launcher->ImpactEffectPath,
                        .Position = Contact.ContactPoint,
                        .Direction = AwayFromSurface,
                    }
                );
            }
        }
    }
}

}  // namespace

const core::TypeDescriptor& ProjectileLauncherComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ProjectileLauncherComponent>(
            "ProjectileLauncher",
            "First-person sample gun under a FirstPersonCamera entity (its ChildOf parent): fires physical balls along "
            "the camera's view on the primary_action input."
        )
            .Field("Enabled", &ProjectileLauncherComponent::Enabled)
            .Field("LaunchSpeedMps", &ProjectileLauncherComponent::LaunchSpeedMps)
            .Field("ProjectileRadiusM", &ProjectileLauncherComponent::ProjectileRadiusM)
            .AtLeast(0.01)
            .Field("ProjectileMassKg", &ProjectileLauncherComponent::ProjectileMassKg)
            .AtLeast(0.01)
            .Field("ProjectileLifetimeSec", &ProjectileLauncherComponent::ProjectileLifetimeSec)
            .AtLeast(0.01)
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
    // Input: the player's keyboard and pad drive the player character.
    world::SystemPlacement PlayerInput{};
    PlayerInput.Name = "first_person_sample.player_character_input";
    PlayerInput.Stage = world::SystemStage::Input;
    if (!Systems.Add<gameplay::PlayerCharacterInputWorld>(
            std::move(PlayerInput),
            gameplay::ApplyPlayerCharacterInput,
            OutError
        )) {
        return false;
    }

    // PrePhysics, before the physics sync: a ball created this tick gets its body in the same physics step.
    world::SystemPlacement Fire{};
    Fire.Name = "first_person_sample.fire_projectiles";
    Fire.Stage = world::SystemStage::PrePhysics;
    Fire.Before = {"physics.sync_from_world"};
    if (!Systems.Add<FireWorld>(std::move(Fire), FireProjectiles, OutError)) {
        return false;
    }

    // PostPhysics: reads the contacts of the physics step that just ran.
    world::SystemPlacement Hits{};
    Hits.Name = "first_person_sample.projectile_hits";
    Hits.Stage = world::SystemStage::PostPhysics;
    return Systems.Add<HitsWorld>(std::move(Hits), RecordProjectileHits, OutError);
}

core::Json FirstPersonSampleModule::Inspect(const world::World& WorldRef) const {
    core::Json Json = core::Json::MakeObject();

    core::Json Launchers = core::Json::MakeArray();
    WorldRef.Each<ProjectileLauncherComponent>([&](world::EntityId Entity,
                                                   const ProjectileLauncherComponent& Launcher) {
        Launchers.PushBack({
            {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
            {"enabled", Launcher.Enabled},
            {"shots_fired", Launcher.ShotsFired},
            {"cooldown_remaining_sec", Launcher.CooldownRemainingSec},
        });
    });

    core::Json Projectiles = core::Json::MakeArray();
    WorldRef.Each<ProjectileComponent, world::TransformComponent>(
        [&](world::EntityId Entity, const ProjectileComponent& Projectile, const world::TransformComponent& Transform) {
            if (Projectile.RemainingLifetimeSec <= 0.0f) {
                return;
            }
            Projectiles.PushBack({
                {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
                {"launcher", gameplay::EntityNameOrEmpty(WorldRef, WorldRef.Resolve(Projectile.Launcher))},
                {"position", gameplay::WorldPositionToJson(Transform.Position)},
                {"remaining_lifetime_sec", Projectile.RemainingLifetimeSec},
                {"first_hit", gameplay::EntityNameOrEmpty(WorldRef, WorldRef.Resolve(Projectile.FirstHit))},
            });
        }
    );

    Json["launchers"] = std::move(Launchers);
    Json["projectiles"] = std::move(Projectiles);
    return Json;
}

}  // namespace plana::games::first_person_sample
