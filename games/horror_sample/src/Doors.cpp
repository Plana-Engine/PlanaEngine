#include "plana/games/horror_sample/Doors.h"

#include <utility>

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

using UseDoorsWorld = gameplay::GameWorld<
    world::Reads<gameplay::InteractionMessage, KeyRingComponent>,
    world::Writes<DoorComponent>,
    world::Sends<gameplay::MoverMoveRequest, world::SoundPlayRequest>>;

// Opens or closes every used door the user may operate, by moving it to its open pose or back to rest.
void UseDoors(UseDoorsWorld& WorldRef) {
    const KeyRingComponent NoKeys{};
    for (const gameplay::InteractionMessage& Interaction : WorldRef.ReadMessages<gameplay::InteractionMessage>()) {
        auto* Door = WorldRef.TryGet<DoorComponent>(WorldRef.Resolve(Interaction.Target));
        if (Door == nullptr) {
            continue;
        }
        const auto* Ring = WorldRef.TryGet<KeyRingComponent>(WorldRef.Resolve(Interaction.Interactor));
        const bool Operated = OperateDoor(*Door, Ring != nullptr ? *Ring : NoKeys);
        const core::SoundCuePath& Sound =
            !Operated ? Door->LockedSound : (Door->Open ? Door->OpenSound : Door->CloseSound);
        if (Sound.IsSet()) {
            WorldRef.SendRequest(world::SoundPlayRequest{.Cue = Sound, .Emitter = Interaction.Target});
        }
        if (!Operated) {
            continue;
        }
        gameplay::MoverMoveRequest Move{.Mover = Interaction.Target};
        if (Door->Open) {
            Move.RotationOffset = glm::angleAxis(core::ToRadians(Door->OpenAngleDeg).Value, core::Axis::Up);
        }
        WorldRef.SendRequest(Move);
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
    return Systems.AddInState<UseDoorsWorld>(HorrorState::Playing, std::move(Use), UseDoors);
}

}  // namespace plana::games::horror_sample
