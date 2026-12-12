#include "plana/games/first_person_sample/FirstPersonSampleModule.h"

#include <algorithm>
#include <format>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameInspect.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::first_person_sample {

namespace {

constexpr core::StringId FireAction = "primary_action"_id;

using SpawnPlayersWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent, gameplay::FirstPersonCameraComponent>>;

// A joining player gets a FirstPersonCharacter at a free PlayerStart, and the scene's camera that rides on nobody yet
// rides on it; without a free start the player controls nothing.
void SpawnPlayer(SpawnPlayersWorld& WorldRef, gameplay::PlayerComponent& Player) {
    const std::optional<world::EntityId> Start = gameplay::FindPlayerStart(WorldRef);
    if (!Start) {
        return;
    }
    gameplay::FirstPersonCameraComponent* Camera = nullptr;
    WorldRef.Each<gameplay::FirstPersonCameraComponent>([&](world::EntityId /*Entity*/,
                                                            gameplay::FirstPersonCameraComponent& Rig) {
        if (Camera == nullptr && !WorldRef.Resolve(Rig.Target).IsValid()) {
            Camera = &Rig;
        }
    });
    const auto& Place = *WorldRef.TryGet<world::TransformComponent>(*Start);
    const world::EntityRef Character = WorldRef.GetCommands().SpawnPrefab(
        prefabs::FirstPersonCharacter(),
        world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation}
    );
    // The player and its camera always take the new character together.
    Player.Controlled = Character;
    if (Camera != nullptr) {
        Camera->Target = Character;
    }
}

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
    const auto* Player =
        WorldRef.TryGet<gameplay::PlayerComponent>(gameplay::FindControllingPlayer(WorldRef, Character));
    return Player != nullptr ? &WorldRef.GetResource<gameplay::PlayerInputs>().ForPlayer(*Player) : nullptr;
}

// Queues the ball prefab of Launcher's latest shot in front of the camera, with the launcher's size, mass, speed and
// lifetime; it enters at the world.apply_commands sync point, before physics, so it flies this tick.
void SpawnBall(
    FireWorld& WorldRef,
    world::EntityId LauncherEntity,
    const ProjectileLauncherComponent& Launcher,
    const world::TransformComponent& CameraTransform
) {
    const f32 DiameterM = Launcher.ProjectileRadiusM * 2.0f;
    const core::Vec3 Forward = CameraTransform.GetForward();
    world::PrefabSpawnOptions Options{
        .Position = CameraTransform.Position.Translated(Forward * Launcher.MuzzleDistanceM),
        .Scale = core::Vec3{DiameterM, DiameterM, DiameterM},
        .Name = std::format("Projectile{}", Launcher.ShotsFired),
    };
    Options.SetRootField(&physics::RigidBodyComponent::MassKg, Launcher.ProjectileMassKg)
        .SetRootField(&physics::RigidBodyComponent::InitialLinearVelocityMps, Forward * Launcher.LaunchSpeedMps)
        .SetRootComponent(
            ProjectileComponent{
                .Launcher = WorldRef.MakeRef(LauncherEntity),
                .RemainingLifetimeSec = Launcher.ProjectileLifetimeSec,
                .ShotNumber = Launcher.ShotsFired,
            }
        );
    (void)WorldRef.GetCommands().SpawnPrefab(prefabs::ProjectileBall(), std::move(Options));
}

// Removes expired balls, then fires a ball from every ready launcher whose player pressed the fire action.
void FireProjectiles(FireWorld& WorldRef) {
    const auto DeltaSec = static_cast<f32>(WorldRef.GetResource<world::FixedTime>().DeltaSec);
    std::vector<LauncherBalls> Balls = AgeProjectiles(WorldRef, DeltaSec);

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
        SpawnBall(WorldRef, LauncherEntity, Launcher, *CameraTransform);
    });
}

// Records the first body each ball touched in the physics step that just ran.
void RecordProjectileHits(HitsWorld& WorldRef) {
    for (const physics::CollisionMessage& Contact : WorldRef.ReadMessages<physics::CollisionMessage>()) {
        if (Contact.IsTriggerOverlap) {
            continue;
        }
        for (const physics::ContactSide& Side : physics::SidesOf(WorldRef, Contact)) {
            const world::EntityId BallEntity = Side.Mine;
            const world::EntityId OtherEntity = Side.Other;
            auto* Projectile = WorldRef.TryGet<ProjectileComponent>(BallEntity);
            if (Projectile == nullptr || Projectile->FirstHit.IsSet() || !OtherEntity.IsValid() ||
                !WorldRef.IsAlive(OtherEntity)) {
                continue;
            }
            Projectile->FirstHit = WorldRef.MakeRef(OtherEntity);
            // The debris flies back out of the other body.
            const core::Vec3 AwayFromSurface = -Side.NormalToOther;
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

void FirstPersonSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<ProjectileLauncherComponent>();
    Components.RegisterComponent<ProjectileComponent>();
}

core::Result<void> FirstPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    // A joining player gets a character first, before the Input systems steer it.
    if (core::Result<void> Added =
            Systems.AddOnPlayerJoined<SpawnPlayersWorld>({.Name = "first_person_sample.spawn_players"}, SpawnPlayer);
        !Added) {
        return Added;
    }

    // Input: the player's keyboard and pad drive the player character.
    world::SystemPlacement PlayerInput{};
    PlayerInput.Name = "first_person_sample.player_character_input";
    PlayerInput.Stage = world::SystemStage::Input;
    if (core::Result<void> Added = Systems.Add<gameplay::PlayerCharacterInputWorld>(
            std::move(PlayerInput),
            gameplay::ApplyPlayerCharacterInput
        );
        !Added) {
        return Added;
    }

    // PrePhysics, before the physics sync: a ball created this tick gets its body in the same physics step.
    world::SystemPlacement Fire{};
    Fire.Name = "first_person_sample.fire_projectiles";
    Fire.Stage = world::SystemStage::PrePhysics;
    Fire.Before = {"physics.sync_from_world"};
    if (core::Result<void> Added = Systems.Add<FireWorld>(std::move(Fire), FireProjectiles); !Added) {
        return Added;
    }

    // PostPhysics: reads the contacts of the physics step that just ran.
    world::SystemPlacement Hits{};
    Hits.Name = "first_person_sample.projectile_hits";
    Hits.Stage = world::SystemStage::PostPhysics;
    return Systems.Add<HitsWorld>(std::move(Hits), RecordProjectileHits);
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
