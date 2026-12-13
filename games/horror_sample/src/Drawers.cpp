#include "plana/games/horror_sample/Drawers.h"

#include <utility>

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
    world::Writes<DrawerComponent>,
    world::Sends<gameplay::MoverMoveRequest, world::SoundPlayRequest>>;

// Pulls out or pushes back every used drawer; one opened for the first time shows its contents where it opens to.
void UseDrawers(UseDrawersWorld& WorldRef) {
    for (const gameplay::InteractionMessage& Interaction : WorldRef.ReadMessages<gameplay::InteractionMessage>()) {
        const world::EntityId Entity = WorldRef.Resolve(Interaction.Target);
        auto* Drawer = WorldRef.TryGet<DrawerComponent>(Entity);
        const auto* Rest = WorldRef.TryGet<gameplay::KinematicMoverRuntimeComponent>(Entity);
        if (Drawer == nullptr || Rest == nullptr || !Rest->HasRest) {
            continue;
        }
        const bool ShowContents = OperateDrawer(*Drawer);
        // The offset is in the parent's axes: the drawer's front, turned by its rest rotation.
        const core::Vec3 OpenOffsetM = (Rest->RestRotation * core::Axis::Forward) * Drawer->OpenDistanceM;
        WorldRef.SendRequest(
            gameplay::MoverMoveRequest{
                .Mover = Interaction.Target,
                .OffsetM = Drawer->Open ? OpenOffsetM : core::Vec3{0.0f, 0.0f, 0.0f},
            }
        );
        if (Drawer->SlideSound.IsSet()) {
            WorldRef.SendRequest(world::SoundPlayRequest{.Sound = Drawer->SlideSound, .Emitter = Interaction.Target});
        }
        if (ShowContents && Drawer->Contents.IsSet()) {
            WorldRef.GetCommands().SpawnPrefab(
                Drawer->Contents,
                world::PrefabSpawnOptions{
                    .Position = Rest->RestPosition.Translated(core::DVec3(OpenOffsetM)),
                    .Rotation = Rest->RestRotation,
                }
            );
        }
    }
}

}  // namespace

const core::TypeDescriptor& DrawerComponent::DescribeType() {
    constexpr core::FieldFlags StateFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<DrawerComponent>(
            "Drawer",
            "Horror sample drawer (a KinematicMover with its origin in the middle of its top face): interact slides it "
            "out toward its front or back; its Contents appear the first time it opens."
        )
            .Field("OpenDistanceM", &DrawerComponent::OpenDistanceM)
            .AtLeast(0.0)
            .Field("Contents", &DrawerComponent::Contents)
            .Field("SlideSound", &DrawerComponent::SlideSound)
            .Field("Open", &DrawerComponent::Open, StateFlags)
            .Field("Emptied", &DrawerComponent::Emptied, StateFlags)
            .Build();
    return Descriptor;
}

bool OperateDrawer(DrawerComponent& Drawer) {
    Drawer.Open = !Drawer.Open;
    const bool FirstOpening = Drawer.Open && !Drawer.Emptied;
    Drawer.Emptied = Drawer.Emptied || Drawer.Open;
    return FirstOpening;
}

void RegisterDrawerComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterComponent<DrawerComponent>();
}

core::Result<void> RegisterDrawerSystems(gameplay::GameSystemRegistrar& Systems) {
    // PostPhysics, after the engine turned this tick's "interact" press into an InteractionMessage; the mover starts
    // sliding the drawer in the next tick's PrePhysics.
    world::SystemPlacement Use{};
    Use.Name = "horror_sample.use_drawers";
    Use.Stage = world::SystemStage::PostPhysics;
    Use.After = {"gameplay.interaction"};
    return Systems.AddInState<UseDrawersWorld>(HorrorState::Playing, std::move(Use), UseDrawers);
}

}  // namespace plana::games::horror_sample
