#include "plana/games/horror_sample/Drawers.h"

#include "plana/core/Math.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using UseDrawersWorld = gameplay::GameWorld<
    world::Reads<gameplay::InteractionMessage, gameplay::KinematicMoverRuntimeComponent>,
    world::Writes<DrawerComponent, gameplay::InteractableComponent>,
    world::Sends<gameplay::MoverMoveRequest, world::SoundPlayRequest>>;

void UseDrawers(UseDrawersWorld& World) {
    for (const gameplay::InteractionMessage& Interaction : World.ReadMessages<gameplay::InteractionMessage>()) {
        const world::EntityId Entity = World.Resolve(Interaction.Target);
        auto* Drawer = World.TryGet<DrawerComponent>(Entity);
        const auto* Rest = World.TryGet<gameplay::KinematicMoverRuntimeComponent>(Entity);
        if (Drawer == nullptr || Rest == nullptr || !Rest->HasRest) {
            continue;
        }
        const DrawerActionResult Result = ApplyDrawerAction(*Drawer, Interaction.Action);
        if (Result == DrawerActionResult::Ignored) {
            continue;
        }
        if (auto* Interactable = World.TryGet<gameplay::InteractableComponent>(Entity)) {
            SyncDrawerAffordances(*Interactable, *Drawer);
        }
        World.SendRequest(DrawerMove(Interaction.Target, *Drawer, Rest->RestRotation));
        if (Drawer->SlideSound.IsSet()) {
            World.SendRequest(world::SoundPlayRequest{.Cue = Drawer->SlideSound, .Emitter = Interaction.Target});
        }
        if (Result == DrawerActionResult::OpenedFirstTime && Drawer->Contents.IsSet()) {
            World.GetCommands().SpawnPrefab(
                Drawer->Contents,
                world::PrefabSpawnOptions{
                    .Position =
                        Rest->RestPosition.Translated(core::DVec3(DrawerOpenOffsetM(*Drawer, Rest->RestRotation))),
                    .Rotation = Rest->RestRotation,
                }
            );
        }
    }
}

}  // namespace

const core::TypeDescriptor& DrawerComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DrawerComponent>(
            "Drawer",
            "Horror sample drawer (a KinematicMover with its origin in the middle of its top face): open and close "
            "affordances slide it; its Contents appear the first time it opens."
        )
            .Field("OpenDistanceM", &DrawerComponent::OpenDistanceM)
            .AtLeast(0.0)
            .Field("Contents", &DrawerComponent::Contents)
            .Field("SlideSound", &DrawerComponent::SlideSound)
            .Field("Open", &DrawerComponent::Open)
            .ReadOnly()
            .Field("Emptied", &DrawerComponent::Emptied)
            .ReadOnly()
            .Build();
    return Descriptor;
}

DrawerActionResult ApplyDrawerAction(DrawerComponent& Drawer, core::StringId Action) {
    if (Action == OpenDrawerAction) {
        if (Drawer.Open) {
            return DrawerActionResult::Ignored;
        }
        Drawer.Open = true;
        const bool FirstOpening = !Drawer.Emptied;
        Drawer.Emptied = true;
        return FirstOpening ? DrawerActionResult::OpenedFirstTime : DrawerActionResult::Opened;
    }
    if (Action == CloseDrawerAction) {
        if (!Drawer.Open) {
            return DrawerActionResult::Ignored;
        }
        Drawer.Open = false;
        return DrawerActionResult::Closed;
    }
    return DrawerActionResult::Ignored;
}

void SyncDrawerAffordances(gameplay::InteractableComponent& Interactable, const DrawerComponent& Drawer) {
    gameplay::SetInteractionActionAvailability(
        Interactable,
        OpenDrawerAction,
        Drawer.Open ? gameplay::InteractionAvailability::Hidden : gameplay::InteractionAvailability::Available
    );
    gameplay::SetInteractionActionAvailability(
        Interactable,
        CloseDrawerAction,
        Drawer.Open ? gameplay::InteractionAvailability::Available : gameplay::InteractionAvailability::Hidden
    );
}

core::Vec3 DrawerOpenOffsetM(const DrawerComponent& Drawer, const core::Quat& RestRotation) {
    return (RestRotation * core::Axis::Forward) * Drawer.OpenDistanceM;
}

gameplay::MoverMoveRequest DrawerMove(
    world::EntityRef Drawer,
    const DrawerComponent& State,
    const core::Quat& RestRotation
) {
    return gameplay::MoverMoveRequest{
        .Mover = Drawer,
        .OffsetM = State.Open ? DrawerOpenOffsetM(State, RestRotation) : core::Vec3{0.0f, 0.0f, 0.0f},
    };
}

void RegisterDrawerComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<DrawerComponent>();
}

void RegisterDrawerSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.use_drawers",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.interaction", "horror_sample.use_doors"}},
        UseDrawers
    );
}

}  // namespace plana::games::horror_sample
