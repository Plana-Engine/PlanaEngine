#include "plana/games/horror_sample/Doors.h"

#include "plana/ai/Perception.h"
#include "plana/core/Math.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using EvaluateDoorAffordancesWorld = gameplay::GameWorld<
    world::Reads<DoorComponent, KeyRingComponent, gameplay::InteractorRuntimeComponent>,
    world::Writes<gameplay::InteractorAffordancesComponent>>;

using UseDoorsWorld = gameplay::GameWorld<
    world::Reads<gameplay::InteractionMessage, KeyRingComponent, world::TransformComponent>,
    world::Writes<DoorComponent, gameplay::InteractableComponent>,
    world::Sends<gameplay::MoverMoveRequest, world::SoundPlayRequest, ai::NoiseRequest>>;

void EvaluateDoorAffordances(EvaluateDoorAffordancesWorld& World) {
    World.Each<KeyRingComponent, gameplay::InteractorRuntimeComponent, gameplay::InteractorAffordancesComponent>(
        [&](world::EntityId /*Entity*/,
            const KeyRingComponent& Ring,
            const gameplay::InteractorRuntimeComponent& Runtime,
            gameplay::InteractorAffordancesComponent& Affordances) {
            Affordances.Target = Runtime.Candidate;
            Affordances.Overrides.clear();
            const auto* Door = World.TryGet<DoorComponent>(Runtime.Candidate);
            if (Door == nullptr || Door->Open || Door->Unlocked || Door->RequiredKey.IsEmpty()) {
                return;
            }
            if (HasKey(Ring, Door->RequiredKey)) {
                Affordances.Overrides.push_back(
                    gameplay::InteractionOverrideItem{
                        .Action = OpenDoorAction,
                        .Availability = gameplay::InteractionAvailability::Available,
                        .Prompt = "prompt.unlock_door",
                    }
                );
            }
        }
    );
}

void UseDoor(UseDoorsWorld& World, world::EntityRef User, world::EntityRef Target, core::StringId Action) {
    const world::EntityId DoorEntity = World.Resolve(Target);
    auto* Door = World.TryGet<DoorComponent>(DoorEntity);
    if (Door == nullptr) {
        return;
    }
    const KeyRingComponent NoKeys{};
    const auto* Ring = World.TryGet<KeyRingComponent>(User);
    const DoorActionResult Result = ApplyDoorAction(*Door, Action, Ring != nullptr ? *Ring : NoKeys);
    if (Result == DoorActionResult::Ignored) {
        return;
    }
    const core::SoundCuePath& Sound = Result == DoorActionResult::Locked
        ? Door->LockedSound
        : (Result == DoorActionResult::Opened ? Door->OpenSound : Door->CloseSound);
    if (Sound.IsSet()) {
        World.SendRequest(world::SoundPlayRequest{.Cue = Sound, .Emitter = Target});
    }
    if (const auto* Place = World.TryGet<world::TransformComponent>(DoorEntity)) {
        World.SendRequest(ai::NoiseRequest{.Source = User, .Position = Place->Position, .RangeM = Door->NoiseRangeM});
    }
    if (Result == DoorActionResult::Locked) {
        return;
    }
    if (auto* Interactable = World.TryGet<gameplay::InteractableComponent>(DoorEntity)) {
        SyncDoorAffordances(*Interactable, *Door);
    }
    World.SendRequest(DoorMove(Target, *Door));
}

void UseDoors(UseDoorsWorld& World) {
    for (const gameplay::InteractionMessage& Interaction : World.ReadMessages<gameplay::InteractionMessage>()) {
        UseDoor(World, Interaction.Interactor, Interaction.Target, Interaction.Action);
    }
}

}  // namespace

const core::TypeDescriptor& DoorComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DoorComponent>(
            "Horror sample hinged door (a KinematicMover with its origin on the hinge): open and close affordances "
            "swing it; with a RequiredKey it stays shut until the user carries that key."
        )
            .Field("RequiredKey", &DoorComponent::RequiredKey)
            .Field("OpenAngleDeg", &DoorComponent::OpenAngleDeg)
            .Field("OpenSound", &DoorComponent::OpenSound)
            .Field("CloseSound", &DoorComponent::CloseSound)
            .Field("LockedSound", &DoorComponent::LockedSound)
            .Field("NoiseRangeM", &DoorComponent::NoiseRangeM)
            .AtLeast(0.0)
            .Field("Unlocked", &DoorComponent::Unlocked)
            .ReadOnly()
            .Field("Open", &DoorComponent::Open)
            .ReadOnly()
            .Build();
    return Descriptor;
}

bool CanOperateDoor(const DoorComponent& Door, const KeyRingComponent& Ring) {
    return Door.RequiredKey.IsEmpty() || Door.Unlocked || HasKey(Ring, Door.RequiredKey);
}

DoorActionResult ApplyDoorAction(DoorComponent& Door, core::StringId Action, const KeyRingComponent& Ring) {
    if (Action == OpenDoorAction) {
        if (Door.Open) {
            return DoorActionResult::Ignored;
        }
        if (!CanOperateDoor(Door, Ring)) {
            return DoorActionResult::Locked;
        }
        if (!Door.RequiredKey.IsEmpty()) {
            Door.Unlocked = true;
        }
        Door.Open = true;
        return DoorActionResult::Opened;
    }
    if (Action == CloseDoorAction) {
        if (!Door.Open) {
            return DoorActionResult::Ignored;
        }
        Door.Open = false;
        return DoorActionResult::Closed;
    }
    return DoorActionResult::Ignored;
}

void SyncDoorAffordances(gameplay::InteractableComponent& Interactable, const DoorComponent& Door) {
    gameplay::SetInteractionActionAvailability(
        Interactable,
        OpenDoorAction,
        Door.Open ? gameplay::InteractionAvailability::Hidden : gameplay::InteractionAvailability::Available
    );
    gameplay::SetInteractionActionAvailability(
        Interactable,
        CloseDoorAction,
        Door.Open ? gameplay::InteractionAvailability::Available : gameplay::InteractionAvailability::Hidden
    );
}

gameplay::MoverMoveRequest DoorMove(world::EntityRef Door, const DoorComponent& State) {
    gameplay::MoverMoveRequest Move{.Mover = Door};
    if (State.Open) {
        Move.RotationOffset = glm::angleAxis(core::ToRadians(State.OpenAngleDeg).Value, core::Axis::Up);
    }
    return Move;
}

void RegisterDoorComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<DoorComponent>();
}

void RegisterDoorSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.evaluate_door_affordances",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.interaction_candidates"},
         .Before = {"gameplay.interaction"}},
        EvaluateDoorAffordances
    );
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.use_doors",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.interaction", "horror_sample.pick_up_keys"}},
        UseDoors
    );
}

}  // namespace plana::games::horror_sample
