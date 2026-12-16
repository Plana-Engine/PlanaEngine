#include "plana/games/horror_sample/Doors.h"

#include "plana/ai/Perception.h"
#include "plana/core/Math.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Keys.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using UseDoorsWorld = gameplay::GameWorld<
    world::Reads<gameplay::InteractionMessage, DoorBlocksChaserMessage, KeyRingComponent, world::TransformComponent>,
    world::Writes<DoorComponent>,
    world::Sends<gameplay::MoverMoveRequest, world::SoundPlayRequest, ai::NoiseRequest>>;

void UseDoor(UseDoorsWorld& World, world::EntityRef User, world::EntityRef Target) {
    auto* Door = World.TryGet<DoorComponent>(Target);
    if (Door == nullptr) {
        return;
    }
    const KeyRingComponent NoKeys{};
    const auto* Ring = World.TryGet<KeyRingComponent>(User);
    const bool Operated = OperateDoor(*Door, Ring != nullptr ? *Ring : NoKeys);
    const core::SoundCuePath& Sound = !Operated ? Door->LockedSound : (Door->Open ? Door->OpenSound : Door->CloseSound);
    if (Sound.IsSet()) {
        World.SendRequest(world::SoundPlayRequest{.Cue = Sound, .Emitter = Target});
    }
    if (const auto* Place = World.TryGet<world::TransformComponent>(Target)) {
        World.SendRequest(ai::NoiseRequest{.Source = User, .Position = Place->Position, .RangeM = Door->NoiseRangeM});
    }
    if (!Operated) {
        return;
    }
    World.SendRequest(DoorMove(Target, *Door));
}

void UseDoors(UseDoorsWorld& World) {
    for (const gameplay::InteractionMessage& Interaction : World.ReadMessages<gameplay::InteractionMessage>()) {
        UseDoor(World, Interaction.Interactor, Interaction.Target);
    }
    for (const DoorBlocksChaserMessage& Blocked : World.ReadMessages<DoorBlocksChaserMessage>()) {
        UseDoor(World, Blocked.Chaser, Blocked.Door);
    }
}

}  // namespace

const core::TypeDescriptor& DoorComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DoorComponent>(
            "Door",
            "Horror sample hinged door (a KinematicMover with its origin on the hinge): interact opens or closes it; "
            "with a RequiredKey it stays shut until the user carries that key."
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

bool OperateDoor(DoorComponent& Door, const KeyRingComponent& Ring) {
    if (!CanOperateDoor(Door, Ring)) {
        return false;
    }
    if (!Door.RequiredKey.IsEmpty()) {
        Door.Unlocked = true;
    }
    Door.Open = !Door.Open;
    return true;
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
        {.Name = "horror_sample.use_doors",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.interaction"}},
        UseDoors
    );
}

}  // namespace plana::games::horror_sample
