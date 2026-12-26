#include "plana/games/first_person_sample/FirstPersonSampleModule.h"

#include <algorithm>
#include <format>
#include <span>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/anim/AnimationComponents.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/gameplay/UiScreen.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/World.h"

namespace plana::games::first_person_sample {

namespace {

constexpr core::StringId FireAction = "primary_action"_id;
// A shot is the word of the player who fired it.
constexpr core::Replicated OwnerDecides{.DecidedBy = core::FieldDecider::Owner};
constexpr std::string_view CrosshairScreen = "game://ui/crosshair.ui.json";

using SpawnPlayersWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent>>;

void SpawnPlayer(SpawnPlayersWorld& World, gameplay::PlayerComponent& Player) {
    Player.Controlled = gameplay::SpawnAtPlayerStart(World, prefabs::FirstPersonCharacter());
}

using FirstPersonModelsWorld = gameplay::GameWorld<
    world::Reads<
        gameplay::FirstPersonCameraComponent,
        gameplay::PlayerComponent,
        WeaponHolderComponent,
        ProjectileLauncherComponent,
        FirstPersonModelComponent,
        world::ChildOfComponent>,
    world::Writes<>,
    world::Sends<gameplay::OpenScreenRequest>>;
using HideOwnBodyWorld = gameplay::GameWorld<
    world::Reads<gameplay::FirstPersonCameraComponent, gameplay::PlayerComponent, anim::LeaderPoseComponent>,
    world::Writes<world::VisibilityComponent>>;
using FireWorld = gameplay::GameWorld<
    world::Reads<
        world::FixedTime,
        gameplay::PlayerInputs,
        gameplay::FirstPersonCameraComponent,
        gameplay::PlayerComponent,
        physics::CharacterControllerComponent,
        WeaponHolderComponent,
        FirstPersonModelComponent,
        world::TransformComponent>,
    world::Writes<ProjectileLauncherComponent>,
    world::Sends<world::ParticleBurstRequest>>;
using LaunchWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, gameplay::GamePhysics, world::ChildOfComponent>,
    world::Writes<ProjectileLauncherComponent, ProjectileComponent>>;
using HitsWorld = gameplay::GameWorld<world::Reads<physics::CollisionMessage>, world::Writes<ProjectileComponent>>;
using ImpactsWorld = gameplay::GameWorld<world::Reads<ProjectileLauncherComponent>, world::Writes<ProjectileComponent>>;

struct LauncherBalls {
    world::EntityId Launcher{};
    u32 LiveCount = 0;
    world::EntityId Oldest{};
    u32 OldestShotNumber = 0;
};

[[nodiscard]] std::vector<LauncherBalls> AgeProjectiles(LaunchWorld& World, f32 DeltaSec) {
    std::vector<LauncherBalls> Balls;
    World.Each<ProjectileComponent>([&](world::EntityId Entity, ProjectileComponent& Projectile) {
        if (Projectile.RemainingLifetimeSec <= 0.0f) {
            return;  // Already queued for removal.
        }
        Projectile.RemainingLifetimeSec = std::max(0.0f, Projectile.RemainingLifetimeSec - DeltaSec);
        if (Projectile.RemainingLifetimeSec <= 0.0f) {
            World.GetCommands().Despawn(Entity);
            return;
        }
        const world::EntityId Launcher = World.Resolve(Projectile.Launcher);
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

template <typename SourceType>
[[nodiscard]] world::EntityId FindEquippedWeapon(const SourceType& World, world::EntityId Character) {
    const auto* const Holder = World.template TryGet<WeaponHolderComponent>(Character);
    return Holder != nullptr ? World.Resolve(Holder->Equipped) : world::EntityId{};
}

void ShowFirstPersonModels(FirstPersonModelsWorld& World) {
    World.Each<gameplay::FirstPersonCameraComponent>([&](world::EntityId CameraEntity,
                                                         const gameplay::FirstPersonCameraComponent& Camera) {
        const world::EntityId Weapon =
            Camera.Enabled ? FindEquippedWeapon(World, gameplay::FindFollowedEntity(World, Camera)) : world::EntityId{};
        bool IsShown = false;
        World.Each<FirstPersonModelComponent, world::ChildOfComponent>([&](world::EntityId ModelEntity,
                                                                           const FirstPersonModelComponent& Model,
                                                                           const world::ChildOfComponent& ChildOf) {
            if (World.Resolve(ChildOf.Parent) != CameraEntity) {
                return;
            }
            if (Weapon.IsValid() && World.Resolve(Model.Weapon) == Weapon) {
                IsShown = true;
            } else {
                World.GetCommands().Despawn(ModelEntity);
            }
        });
        const auto* const Launcher = World.TryGet<ProjectileLauncherComponent>(Weapon);
        if (IsShown || Launcher == nullptr || !Launcher->FirstPersonModel.IsSet()) {
            return;
        }
        world::PrefabSpawnOptions Options{.Parent = World.MakeRef(CameraEntity)};
        Options.SetRootField(&FirstPersonModelComponent::Weapon, World.MakeRef(Weapon));
        World.GetCommands().SpawnPrefab(Launcher->FirstPersonModel, std::move(Options));
        World.SendRequest(gameplay::OpenScreenRequest{.Path = core::UiScreenPath(CrosshairScreen)});
    });
}

// Only the others see a player's body.
void HideOwnBody(HideOwnBodyWorld& World) {
    World.Each<anim::LeaderPoseComponent, world::VisibilityComponent>(
        [&](world::EntityId Entity, const anim::LeaderPoseComponent& Body, const world::VisibilityComponent&) {
            const world::EntityId Character = World.Resolve(Body.Leader);
            const world::EntityId OwnCamera = World.Find<gameplay::FirstPersonCameraComponent>(
                [&](world::EntityId, const gameplay::FirstPersonCameraComponent& Camera) {
                    return Camera.Enabled && gameplay::FindFollowedEntity(World, Camera) == Character;
                }
            );
            const auto Shown = OwnCamera.IsValid() ? world::Visibility::Hidden : world::Visibility::Inherited;
            World.Set(Entity, world::VisibilityComponent{.Value = Shown});
        }
    );
}

[[nodiscard]] world::EntityId FindFirstPersonCamera(const FireWorld& World, world::EntityId Character) {
    return World.Find<gameplay::FirstPersonCameraComponent, world::TransformComponent>(
        [&](world::EntityId, const gameplay::FirstPersonCameraComponent& Camera, const world::TransformComponent&) {
            return Camera.Enabled && gameplay::FindFollowedEntity(World, Camera) == Character;
        }
    );
}

void FlashMuzzle(const FireWorld& World, world::EntityId Weapon) {
    World.Each<FirstPersonModelComponent>([&](world::EntityId, const FirstPersonModelComponent& Model) {
        if (World.Resolve(Model.Weapon) == Weapon) {
            World.SendRequest(world::ParticleBurstRequest{.Effect = Model.MuzzleFlash});
        }
    });
}

void FireProjectiles(FireWorld& World) {
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    World.Each<ProjectileLauncherComponent>([&](world::EntityId, ProjectileLauncherComponent& Launcher) {
        Launcher.CooldownRemainingSec = std::max(0.0f, Launcher.CooldownRemainingSec - DeltaSec);
    });

    World.Each<gameplay::PlayerComponent>([&](world::EntityId, const gameplay::PlayerComponent& Player) {
        const world::EntityId Character = World.Resolve(Player.Controlled);
        const auto* const Controller = World.TryGet<physics::CharacterControllerComponent>(Character);
        const world::EntityId Weapon = FindEquippedWeapon(World, Character);
        auto* const Launcher = World.TryGet<ProjectileLauncherComponent>(Weapon);
        if (Controller == nullptr || !Controller->Enabled || Launcher == nullptr || !Launcher->Enabled ||
            Launcher->CooldownRemainingSec > 0.0f ||
            !World.GetResource<gameplay::PlayerInputs>().ForPlayer(Player).WasActionPressed(FireAction)) {
            return;
        }
        const auto* const Aim = World.TryGet<world::TransformComponent>(FindFirstPersonCamera(World, Character));
        if (Aim == nullptr) {
            return;
        }
        ++Launcher->ShotsFired;
        Launcher->AimPosition = Aim->Position;
        Launcher->AimDirection = Aim->GetForward();
        Launcher->CooldownRemainingSec = Launcher->FireIntervalSec;
        FlashMuzzle(World, Weapon);
    });
}

// The muzzle, or where the ball meets something on its way there: a wall can stand closer than the muzzle reaches.
[[nodiscard]] core::WorldPosition64 FindBallStart(
    const LaunchWorld& World,
    world::EntityId Shooter,
    const ProjectileLauncherComponent& Launcher
) {
    const core::WorldPosition64 Muzzle =
        Launcher.AimPosition.Translated(Launcher.AimDirection * Launcher.MuzzleDistanceM);
    const physics::SweepHit Obstacle = World.GetResource<gameplay::GamePhysics>().SweepSphereClosest({
        .Start = Launcher.AimPosition,
        .End = Muzzle,
        .Radius = Launcher.ProjectileRadiusM,
        .Filter = {.IgnoreSensors = true, .IgnoreEntities = std::span(&Shooter, 1)},
    });
    return Obstacle.Hit ? Obstacle.CentroidAtHit : Muzzle;
}

void SpawnBall(
    LaunchWorld& World,
    world::EntityId LauncherEntity,
    const ProjectileLauncherComponent& Launcher,
    const core::WorldPosition64& Start
) {
    const f32 DiameterM = Launcher.ProjectileRadiusM * 2.0f;
    world::PrefabSpawnOptions Options{
        .Position = Start,
        .Scale = core::Vec3{DiameterM, DiameterM, DiameterM},
        .Name = std::format("Projectile{}", Launcher.ShotsLaunched),
    };
    Options.SetRootField(&physics::RigidBodyComponent::MassKg, Launcher.ProjectileMassKg)
        .SetRootField(
            &physics::RigidBodyComponent::InitialLinearVelocityMps,
            Launcher.AimDirection * Launcher.LaunchSpeedMps
        )
        .SetRootComponent(
            ProjectileComponent{
                .Launcher = World.MakeRef(LauncherEntity),
                .RemainingLifetimeSec = Launcher.ProjectileLifetimeSec,
                .ShotNumber = Launcher.ShotsLaunched,
            }
        );
    World.GetCommands().SpawnPrefab(prefabs::ProjectileBall(), std::move(Options));
}

// The balls push the crates, so the host makes them, also for a shot that another machine fired.
void LaunchProjectiles(LaunchWorld& World) {
    const std::vector<LauncherBalls> Balls = AgeProjectiles(World, World.GetResource<world::FixedTime>().DeltaSec);

    World.Each<ProjectileLauncherComponent, world::ChildOfComponent>([&](world::EntityId Weapon,
                                                                         ProjectileLauncherComponent& Launcher,
                                                                         const world::ChildOfComponent& ChildOf) {
        if (Launcher.ShotsLaunched == Launcher.ShotsFired) {
            return;
        }
        Launcher.ShotsLaunched = Launcher.ShotsFired;
        const auto Live = std::ranges::find(Balls, Weapon, &LauncherBalls::Launcher);
        if (Live != Balls.end() && Launcher.MaxLiveProjectiles > 0u && Live->LiveCount >= Launcher.MaxLiveProjectiles) {
            if (auto* Oldest = World.TryGet<ProjectileComponent>(Live->Oldest)) {
                Oldest->RemainingLifetimeSec = 0.0f;
            }
            World.GetCommands().Despawn(Live->Oldest);
        }
        SpawnBall(World, Weapon, Launcher, FindBallStart(World, World.Resolve(ChildOf.Parent), Launcher));
    });
}

void RecordProjectileHits(HitsWorld& World) {
    for (const physics::CollisionMessage& Contact : World.ReadMessages<physics::CollisionMessage>()) {
        for (const physics::ContactSide& Side : physics::SidesOf(World, Contact)) {
            const world::EntityId BallEntity = Side.Mine;
            const world::EntityId OtherEntity = Side.Other;
            auto* Projectile = World.TryGet<ProjectileComponent>(BallEntity);
            if (Projectile == nullptr || Projectile->FirstHit.IsSet() || !OtherEntity.IsValid() ||
                !World.IsAlive(OtherEntity)) {
                continue;
            }
            Projectile->FirstHit = World.MakeRef(OtherEntity);
            Projectile->HitPosition = Contact.ContactPoint;
            Projectile->HitNormal = -Side.NormalToOther;
        }
    }
}

void ShowImpacts(ImpactsWorld& World) {
    World.Each<ProjectileComponent>([&](world::EntityId, ProjectileComponent& Projectile) {
        if (Projectile.ShowedImpact || !Projectile.FirstHit.IsSet()) {
            return;
        }
        Projectile.ShowedImpact = true;
        const auto* const Launcher = World.TryGet<ProjectileLauncherComponent>(World.Resolve(Projectile.Launcher));
        if (Launcher != nullptr && Launcher->ImpactEffect.IsSet()) {
            World.GetCommands().SpawnPrefab(
                Launcher->ImpactEffect,
                world::PrefabSpawnOptions{
                    .Position = Projectile.HitPosition,
                    .Rotation = core::RotationFacing(Projectile.HitNormal),
                }
            );
        }
    });
}

}  // namespace

const core::TypeDescriptor& WeaponHolderComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WeaponHolderComponent>(
            "First-person sample character that carries weapons as its ChildOf children and fires the equipped one."
        )
            .Field("Equipped", &WeaponHolderComponent::Equipped)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ProjectileLauncherComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ProjectileLauncherComponent>(
            "First-person sample weapon: while a player's character has it equipped (WeaponHolder), primary_action "
            "fires physical balls along that character's first-person view."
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
            .Field("FirstPersonModel", &ProjectileLauncherComponent::FirstPersonModel)
            .Field("ImpactEffect", &ProjectileLauncherComponent::ImpactEffect)
            .Field("CooldownRemainingSec", &ProjectileLauncherComponent::CooldownRemainingSec)
            .ReadOnlyNotSaved()
            .Field("ShotsFired", &ProjectileLauncherComponent::ShotsFired, OwnerDecides)
            .ReadOnlyNotSaved()
            .Field("AimPosition", &ProjectileLauncherComponent::AimPosition, OwnerDecides)
            .Describe("Eye position at the last shot")
            .ReadOnlyNotSaved()
            .Field("AimDirection", &ProjectileLauncherComponent::AimDirection, OwnerDecides)
            .Describe("Direction of the last shot")
            .ReadOnlyNotSaved()
            .Field("ShotsLaunched", &ProjectileLauncherComponent::ShotsLaunched)
            .Describe("Shots the host has made a ball for; it catches up with ShotsFired")
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FirstPersonModelComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FirstPersonModelComponent>(
            "What a first-person camera shows of the weapon its character has equipped; looks only, spawned under the "
            "camera from the weapon's first_person_model prefab."
        )
            .Field("Weapon", &FirstPersonModelComponent::Weapon)
            .Field("MuzzleFlash", &FirstPersonModelComponent::MuzzleFlash)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ProjectileComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ProjectileComponent>(
            "First-person sample ball fired by a ProjectileLauncher; removed when its lifetime runs out."
        )
            .Field("Launcher", &ProjectileComponent::Launcher, core::Replicated{})
            .Field("RemainingLifetimeSec", &ProjectileComponent::RemainingLifetimeSec)
            .Field("ShotNumber", &ProjectileComponent::ShotNumber)
            .Field("FirstHit", &ProjectileComponent::FirstHit, core::Replicated{})
            .ReadOnlyNotSaved()
            .Field("HitPosition", &ProjectileComponent::HitPosition, core::Replicated{})
            .ReadOnlyNotSaved()
            .Field("HitNormal", &ProjectileComponent::HitNormal, core::Replicated{})
            .Describe("Away from what it hit")
            .ReadOnlyNotSaved()
            .Field("ShowedImpact", &ProjectileComponent::ShowedImpact)
            .Describe("This machine has shown the impact effect")
            .ReadOnlyNotSaved()
            .Build();
    return Descriptor;
}

void FirstPersonSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<WeaponHolderComponent>();
    Components.RegisterComponent<ProjectileLauncherComponent>();
    Components.RegisterComponent<FirstPersonModelComponent>();
    Components.RegisterComponent<ProjectileComponent>();
}

void FirstPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddOnPlayerJoined({.Name = "first_person_sample.spawn_player"}, SpawnPlayer);

    Systems.Add(
        {.Name = "first_person_sample.apply_player_character_input", .Stage = world::SystemStage::Input},
        gameplay::ApplyPlayerCharacterInput
    );

    Systems.Add(
        {.Name = "first_person_sample.show_first_person_models", .Stage = world::SystemStage::PrePhysics},
        ShowFirstPersonModels
    );

    Systems.Add({.Name = "first_person_sample.hide_own_body", .Stage = world::SystemStage::PrePhysics}, HideOwnBody);

    Systems.Add(
        {.Name = "first_person_sample.fire_projectiles", .Stage = world::SystemStage::PrePhysics},
        FireProjectiles
    );

    Systems.Add(
        {.Name = "first_person_sample.launch_projectiles",
         .Stage = world::SystemStage::PrePhysics,
         .After = {"first_person_sample.fire_projectiles"},
         .Machines = world::RunsOn::HostOnly},
        LaunchProjectiles
    );

    Systems.Add(
        {.Name = "first_person_sample.record_projectile_hits",
         .Stage = world::SystemStage::PostPhysics,
         .Machines = world::RunsOn::HostOnly},
        RecordProjectileHits
    );

    Systems.Add(
        {.Name = "first_person_sample.show_impacts",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"first_person_sample.record_projectile_hits"}},
        ShowImpacts
    );
}

}  // namespace plana::games::first_person_sample
