#include "plana/games/horror_sample/Doors.h"

#include <utility>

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

// User uses the door entity Target: it opens or closes when the user may operate it (moving to its open pose or back
// to rest), and is heard either way.
void UseDoor(UseDoorsWorld& WorldRef, world::EntityRef User, world::EntityRef Target) {
    auto* Door = WorldRef.TryGet<DoorComponent>(WorldRef.Resolve(Target));
    if (Door == nullptr) {
        return;
    }
    const KeyRingComponent NoKeys{};
    const auto* Ring = WorldRef.TryGet<KeyRingComponent>(WorldRef.Resolve(User));
    const bool Operated = OperateDoor(*Door, Ring != nullptr ? *Ring : NoKeys);
    const core::SoundCuePath& Sound = !Operated ? Door->LockedSound : (Door->Open ? Door->OpenSound : Door->CloseSound);
    if (Sound.IsSet()) {
        WorldRef.SendRequest(world::SoundPlayRequest{.Cue = Sound, .Emitter = Target});
    }
    if (const auto* Place = WorldRef.TryGet<world::TransformComponent>(WorldRef.Resolve(Target))) {
        WorldRef.SendRequest(
            ai::NoiseRequest{.Source = User, .Position = Place->Position, .RangeM = Door->NoiseRangeM}
        );
    }
    if (!Operated) {
        return;
    }
    gameplay::MoverMoveRequest Move{.Mover = Target};
    if (Door->Open) {
        Move.RotationOffset = glm::angleAxis(core::ToRadians(Door->OpenAngleDeg).Value, core::Axis::Up);
    }
    WorldRef.SendRequest(Move);
}

// Opens or closes every door a player used, and opens the doors in the chaser's way.
void UseDoors(UseDoorsWorld& WorldRef) {
    for (const gameplay::InteractionMessage& Interaction : WorldRef.ReadMessages<gameplay::InteractionMessage>()) {
        UseDoor(WorldRef, Interaction.Interactor, Interaction.Target);
    }
    for (const DoorBlocksChaserMessage& Blocked : WorldRef.ReadMessages<DoorBlocksChaserMessage>()) {
        UseDoor(WorldRef, Blocked.Chaser, Blocked.Door);
    }
}

}  // namespace

const core::TypeDescriptor& DoorComponent::DescribeType() {
    constexpr core::FieldFlags StateFlags = core::FieldFlags::Inspectable;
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
            .Field("Unlocked", &DoorComponent::Unlocked, StateFlags)
            .Field("Open", &DoorComponent::Open, StateFlags)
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

void RegisterDoorComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<DoorComponent>();
}

core::Result<void> RegisterDoorSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, after the engine turned this tick's "interact" press into an InteractionMessage; the mover starts
    // turning the door in the next tick's PrePhysics.
    world::SystemPlacement Use{};
    Use.Name = "horror_sample.use_doors";
    Use.Stage = world::SystemStage::PostPhysics;
    Use.After = {"gameplay.interaction"};
    return Systems.AddInState(HorrorState::Playing, std::move(Use), UseDoors);
}

}  // namespace plana::games::horror_sample
