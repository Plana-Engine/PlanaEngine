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
    world::Writes<DrawerComponent>,
    world::Sends<gameplay::MoverMoveRequest, world::SoundPlayRequest>>;

void UseDrawers(UseDrawersWorld& WorldRef) {
    for (const gameplay::InteractionMessage& Interaction : WorldRef.ReadMessages<gameplay::InteractionMessage>()) {
        const world::EntityId Entity = WorldRef.Resolve(Interaction.Target);
        auto* Drawer = WorldRef.TryGet<DrawerComponent>(Entity);
        const auto* Rest = WorldRef.TryGet<gameplay::KinematicMoverRuntimeComponent>(Entity);
        if (Drawer == nullptr || Rest == nullptr || !Rest->HasRest) {
            continue;
        }
        const bool ShowContents = OperateDrawer(*Drawer);
        WorldRef.SendRequest(DrawerMove(Interaction.Target, *Drawer, Rest->RestRotation));
        if (Drawer->SlideSound.IsSet()) {
            WorldRef.SendRequest(world::SoundPlayRequest{.Cue = Drawer->SlideSound, .Emitter = Interaction.Target});
        }
        if (ShowContents && Drawer->Contents.IsSet()) {
            WorldRef.GetCommands().SpawnPrefab(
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
    constexpr core::FieldFlags StateFlags = core::FieldFlags::Transient | core::FieldFlags::ReadOnly;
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

core::Result<void> RegisterDrawerSystems(gameplay::GameSystemRegistrar& Systems) {
    return Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.use_drawers",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.interaction"}},
        UseDrawers
    );
}

}  // namespace plana::games::horror_sample
