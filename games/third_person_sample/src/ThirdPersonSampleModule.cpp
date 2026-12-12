#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"

#include <optional>
#include <span>
#include <utility>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/GameInspect.h"
#include "plana/gameplay/PlayerCharacterInput.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/games/third_person_sample/Prefabs.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::third_person_sample {

namespace {

using CourseGoalWorld = gameplay::GameWorld<
    world::Reads<world::FixedTime, CourseGoalComponent, physics::CollisionMessage>,
    world::Writes<CourseRunnerComponent>>;

// Records the first goal each runner enters. Goals are trigger volumes, so the physics step reports an overlap event
// when a runner's character enters one; no goal geometry is computed here.
void RecordFinishedRunners(CourseGoalWorld& WorldRef) {
    const std::span<const physics::CollisionMessage> Contacts = WorldRef.ReadMessages<physics::CollisionMessage>();
    for (const physics::CollisionMessage& Contact : Contacts) {
        if (!Contact.IsTriggerOverlap) {
            continue;
        }
        for (const physics::ContactSide& Side : physics::SidesOf(WorldRef, Contact)) {
            const world::EntityId RunnerEntity = Side.Mine;
            const world::EntityId GoalEntity = Side.Other;
            auto* Runner = WorldRef.TryGet<CourseRunnerComponent>(RunnerEntity);
            const auto* Goal = WorldRef.TryGet<CourseGoalComponent>(GoalEntity);
            if (Runner == nullptr || Goal == nullptr || !Runner->Enabled || !Goal->Enabled || Runner->Finished) {
                continue;
            }
            Runner->Finished = true;
            Runner->FinishedSimTick = WorldRef.GetResource<world::FixedTime>().Tick;
            Runner->FinishedGoal = WorldRef.MakeRef(GoalEntity);
        }
    }
}

using SpawnPlayersWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent, gameplay::ThirdPersonCameraComponent>>;

// Spawns a PlayerMannequin at a free PlayerStart, puts Player in control of it and points the scene's camera that
// followed Previous (or nobody, an unset Previous) at it; nothing when there is no free start, so the player controls
// nothing.
template <typename GameWorldType>
void SpawnMannequinAtStart(GameWorldType& WorldRef, gameplay::PlayerComponent& Player, world::EntityRef Previous) {
    const std::optional<world::EntityId> Start = gameplay::FindPlayerStart(WorldRef);
    if (!Start) {
        return;
    }
    gameplay::ThirdPersonCameraComponent* Camera = nullptr;
    WorldRef.template Each<gameplay::ThirdPersonCameraComponent>([&](world::EntityId /*Entity*/,
                                                                     gameplay::ThirdPersonCameraComponent& Rig) {
        if (Camera == nullptr && Rig.Target.Id == Previous.Id) {
            Camera = &Rig;
        }
    });
    const auto& Place = *WorldRef.template TryGet<world::TransformComponent>(*Start);
    const world::EntityRef Character = WorldRef.GetCommands().SpawnPrefab(
        prefabs::PlayerMannequin(),
        world::PrefabSpawnOptions{.Position = Place.Position, .Rotation = Place.Rotation}
    );
    // The player and its camera always take the new character together.
    Player.Controlled = Character;
    if (Camera != nullptr) {
        Camera->Target = Character;
    }
}

// A joining player gets a PlayerMannequin at a free PlayerStart, and the camera that follows nobody yet follows it.
void SpawnPlayer(SpawnPlayersWorld& WorldRef, gameplay::PlayerComponent& Player) {
    SpawnMannequinAtStart(WorldRef, Player, world::EntityRef{});
}

using FallDespawnWorld = gameplay::GameWorld<
    world::Reads<FallRespawnComponent, world::TransformComponent, gameplay::PlayerComponent>,
    world::Writes<FallRespawnPendingComponent>>;

// A player's character below its FallRespawn height is despawned, and the player is marked for a new one.
void DespawnFallenCharacters(FallDespawnWorld& WorldRef) {
    WorldRef.Each<gameplay::PlayerComponent>([&](world::EntityId PlayerEntity,
                                                 const gameplay::PlayerComponent& Player) {
        const world::EntityId Character = WorldRef.Resolve(Player.Controlled);
        const auto* const Fall = WorldRef.TryGet<FallRespawnComponent>(Character);
        const auto* const Transform = WorldRef.TryGet<world::TransformComponent>(Character);
        if (Fall != nullptr && Transform != nullptr && Transform->Position.Y < Fall->MinHeightM) {
            WorldRef.GetCommands().Despawn(Character);
            WorldRef.GetCommands().Insert(PlayerEntity, FallRespawnPendingComponent{.Fallen = Player.Controlled});
        }
    });
}

using FallRespawnWorld = gameplay::GameWorld<
    world::Reads<gameplay::PlayerStartComponent, world::TransformComponent>,
    world::Writes<gameplay::PlayerComponent, gameplay::ThirdPersonCameraComponent, FallRespawnPendingComponent>>;

// A later stage than the despawn, so the fallen character is gone: the marked player gets a new character at a
// PlayerStart, like a joining one.
void RespawnFallenPlayers(FallRespawnWorld& WorldRef) {
    WorldRef.Each<gameplay::PlayerComponent, FallRespawnPendingComponent>(
        [&](world::EntityId PlayerEntity, gameplay::PlayerComponent& Player, FallRespawnPendingComponent& Pending) {
            SpawnMannequinAtStart(WorldRef, Player, Pending.Fallen);
            WorldRef.GetCommands().template Remove<FallRespawnPendingComponent>(PlayerEntity);
        }
    );
}

}  // namespace

const core::TypeDescriptor& FallRespawnComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FallRespawnComponent>(
            "FallRespawn",
            "Third-person sample: a player's character below MinHeightM (off the course) starts again at a "
            "PlayerStart."
        )
            .Field("MinHeightM", &FallRespawnComponent::MinHeightM)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& FallRespawnPendingComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<FallRespawnPendingComponent>(
            "FallRespawnPending",
            "Third-person sample: a player whose fallen character was despawned gets a new one at a PlayerStart."
        )
            .Field("Fallen", &FallRespawnPendingComponent::Fallen, core::FieldFlags::Inspectable)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CourseGoalComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseGoalComponent>(
            "CourseGoal",
            "Third-person sample course goal: the entity's trigger Collider is the area a runner must enter."
        )
            .Field("Enabled", &CourseGoalComponent::Enabled)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CourseRunnerComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CourseRunnerComponent>(
            "CourseRunner",
            "Third-person sample course runner: a character that keeps its own course result (finished, when, where)."
        )
            .Field("Enabled", &CourseRunnerComponent::Enabled)
            .Field("Finished", &CourseRunnerComponent::Finished, TelemetryFlags)
            .Field("FinishedSimTick", &CourseRunnerComponent::FinishedSimTick, TelemetryFlags)
            .Field("FinishedGoal", &CourseRunnerComponent::FinishedGoal, TelemetryFlags)
            .Build();
    return Descriptor;
}

void ThirdPersonSampleModule::OnRegisterComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<CourseGoalComponent>();
    Components.RegisterComponent<CourseRunnerComponent>();
    Components.RegisterComponent<FallRespawnComponent>();
    Components.RegisterComponent<FallRespawnPendingComponent>();
}

core::Result<void> ThirdPersonSampleModule::OnRegisterSystems(gameplay::GameSystemRegistrar& Systems) {
    // A joining player gets a character first, before the Input systems steer it.
    if (core::Result<void> Added =
            Systems.AddOnPlayerJoined<SpawnPlayersWorld>({.Name = "third_person_sample.spawn_players"}, SpawnPlayer);
        !Added) {
        return Added;
    }
    // Input: a fallen character is despawned; the Input stage's sync point removes it.
    world::SystemPlacement FallDespawn{};
    FallDespawn.Name = "third_person_sample.fall_despawn";
    FallDespawn.Stage = world::SystemStage::Input;
    if (core::Result<void> Added = Systems.Add<FallDespawnWorld>(std::move(FallDespawn), DespawnFallenCharacters);
        !Added) {
        return Added;
    }
    // PrePhysics: the player gets its new character before physics places it.
    world::SystemPlacement Fall{};
    Fall.Name = "third_person_sample.fall_respawn";
    Fall.Stage = world::SystemStage::PrePhysics;
    if (core::Result<void> Added = Systems.Add<FallRespawnWorld>(std::move(Fall), RespawnFallenPlayers); !Added) {
        return Added;
    }

    // Input: the player's keyboard and pad drive the player character.
    world::SystemPlacement PlayerInput{};
    PlayerInput.Name = "third_person_sample.player_character_input";
    PlayerInput.Stage = world::SystemStage::Input;
    if (core::Result<void> Added = Systems.Add<gameplay::PlayerCharacterInputWorld>(
            std::move(PlayerInput),
            gameplay::ApplyPlayerCharacterInput
        );
        !Added) {
        return Added;
    }

    // PostPhysics: reads the trigger overlaps of the physics step that just ran.
    world::SystemPlacement Description{};
    Description.Name = "third_person_sample.course_goal";
    Description.Stage = world::SystemStage::PostPhysics;
    return Systems.Add<CourseGoalWorld>(std::move(Description), RecordFinishedRunners);
}

core::Json ThirdPersonSampleModule::Inspect(const world::World& WorldRef) const {
    core::Json Json = core::Json::MakeObject();

    core::Json Runners = core::Json::MakeArray();
    WorldRef.Each<CourseRunnerComponent, physics::CharacterControllerComponent, world::TransformComponent>(
        [&](world::EntityId Entity,
            const CourseRunnerComponent& Runner,
            const physics::CharacterControllerComponent& /*Character*/,
            const world::TransformComponent& Transform) {
            if (!Runner.Enabled) {
                return;
            }
            const auto* CharacterRun = WorldRef.TryGet<physics::CharacterControllerRuntimeComponent>(Entity);
            const physics::CharacterControllerRuntimeComponent NoRuntime{};
            const physics::CharacterControllerRuntimeComponent& Movement =
                (CharacterRun != nullptr) ? *CharacterRun : NoRuntime;
            Runners.PushBack({
                {"name", gameplay::EntityNameOrEmpty(WorldRef, Entity)},
                {"player_controlled", gameplay::FindControllingPlayer(WorldRef, Entity).IsValid()},
                {"position", gameplay::WorldPositionToJson(Transform.Position)},
                {"movement_state", core::EnumName(Movement.State)},
                {"grounded", Movement.IsGrounded},
                {"finished", Runner.Finished},
                {"finished_sim_tick", Runner.Finished ? core::Json(Runner.FinishedSimTick) : core::Json()},
                {"finished_goal", gameplay::EntityNameOrEmpty(WorldRef, WorldRef.Resolve(Runner.FinishedGoal))},
            });
        }
    );

    core::Json Goals = core::Json::MakeArray();
    WorldRef.Each<CourseGoalComponent>([&](world::EntityId Entity, const CourseGoalComponent& Goal) {
        if (Goal.Enabled) {
            Goals.PushBack(gameplay::EntityNameOrEmpty(WorldRef, Entity));
        }
    });

    Json["runners"] = std::move(Runners);
    Json["goals"] = std::move(Goals);
    return Json;
}

}  // namespace plana::games::third_person_sample
