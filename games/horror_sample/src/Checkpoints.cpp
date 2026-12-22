#include "plana/games/horror_sample/Checkpoints.h"

#include <algorithm>

#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Interaction.h"
#include "plana/gameplay/KinematicMover.h"
#include "plana/gameplay/SaveGame.h"
#include "plana/games/horror_sample/Doors.h"
#include "plana/games/horror_sample/Drawers.h"
#include "plana/games/horror_sample/Flow.h"
#include "plana/games/horror_sample/Messages.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::games::horror_sample {

namespace {

using RestoreWorld = gameplay::GameWorld<
    world::Reads<world::TransformComponent>,
    world::Writes<CheckpointResource, DoorComponent, DrawerComponent, gameplay::InteractableComponent>,
    world::Sends<gameplay::MoverMoveRequest>>;
using SaveWorld = gameplay::GameWorld<
    world::Reads<KeyPickedUpMessage, DoorComponent, DrawerComponent>,
    world::Writes<CheckpointResource>,
    world::Sends<gameplay::SaveGameRequest>>;

[[nodiscard]] bool Holds(const std::vector<world::EntityRef>& List, world::EntityRef Entity) {
    return std::ranges::contains(List, Entity.Id, &world::EntityRef::Id);
}

void RestoreCheckpoint(RestoreWorld& World) {
    CheckpointResource& Checkpoint = World.GetResource<CheckpointResource>();
    if (Checkpoint.Restored) {
        return;
    }
    Checkpoint.Restored = true;
    World.Each<DoorComponent>([&](world::EntityId Entity, DoorComponent& Door) {
        const world::EntityRef Ref = World.MakeRef(Entity);
        Door.Unlocked = Holds(Checkpoint.UnlockedDoors, Ref);
        Door.Open = Holds(Checkpoint.OpenDoors, Ref);
        if (auto* Interactable = World.TryGet<gameplay::InteractableComponent>(Entity)) {
            SyncDoorAffordances(*Interactable, Door);
        }
        if (Door.Open) {
            World.SendRequest(DoorMove(Ref, Door));
        }
    });
    World.Each<DrawerComponent, world::TransformComponent>(
        [&](world::EntityId Entity, DrawerComponent& Drawer, const world::TransformComponent& Rest) {
            const world::EntityRef Ref = World.MakeRef(Entity);
            Drawer.Emptied = Holds(Checkpoint.EmptiedDrawers, Ref);
            Drawer.Open = Holds(Checkpoint.OpenDrawers, Ref);
            if (auto* Interactable = World.TryGet<gameplay::InteractableComponent>(Entity)) {
                SyncDrawerAffordances(*Interactable, Drawer);
            }
            if (Drawer.Open) {
                World.SendRequest(DrawerMove(Ref, Drawer, Rest.Rotation));
            }
        }
    );
}

void SaveCheckpoint(SaveWorld& World) {
    if (World.ReadMessages<KeyPickedUpMessage>().empty()) {
        return;
    }
    CheckpointResource& Checkpoint = World.GetResource<CheckpointResource>();
    Checkpoint = CheckpointResource{.Reached = true, .Restored = true};
    World.Each<DoorComponent>([&](world::EntityId Entity, const DoorComponent& Door) {
        if (Door.Unlocked) {
            Checkpoint.UnlockedDoors.push_back(World.MakeRef(Entity));
        }
        if (Door.Open) {
            Checkpoint.OpenDoors.push_back(World.MakeRef(Entity));
        }
    });
    World.Each<DrawerComponent>([&](world::EntityId Entity, const DrawerComponent& Drawer) {
        if (Drawer.Open) {
            Checkpoint.OpenDrawers.push_back(World.MakeRef(Entity));
        }
        if (Drawer.Emptied) {
            Checkpoint.EmptiedDrawers.push_back(World.MakeRef(Entity));
        }
    });
    World.SendRequest(gameplay::SaveGameRequest{.Slot = CheckpointSlot});
}

}  // namespace

const core::TypeDescriptor& CheckpointResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CheckpointResource>(
            "Horror sample checkpoint record: whether one was saved, and the doors and drawers to put back after "
            "loading it."
        )
            .Field("Reached", &CheckpointResource::Reached)
            .Field("UnlockedDoors", &CheckpointResource::UnlockedDoors)
            .Field("OpenDoors", &CheckpointResource::OpenDoors)
            .Field("OpenDrawers", &CheckpointResource::OpenDrawers)
            .Field("EmptiedDrawers", &CheckpointResource::EmptiedDrawers)
            .Field("Restored", &CheckpointResource::Restored)
            .ReadOnly()
            .Build();
    return Descriptor;
}

void RegisterCheckpointComponents(gameplay::GameComponentRegistrar& Components) {
    Components.RegisterGameResource<CheckpointResource>();
}

void RegisterCheckpointSystems(gameplay::GameSystemRegistrar& Systems) {
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.restore_checkpoint",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"gameplay.camera_rig"},
         .Before = {"gameplay.interaction_candidates", "horror_sample.use_doors", "horror_sample.use_drawers"}},
        RestoreCheckpoint
    );
    Systems.AddInState(
        HorrorState::Playing,
        {.Name = "horror_sample.save_checkpoint",
         .Stage = world::SystemStage::PostPhysics,
         .After = {"horror_sample.pick_up_keys", "horror_sample.use_doors", "horror_sample.use_drawers"}},
        SaveCheckpoint
    );
}

}  // namespace plana::games::horror_sample
