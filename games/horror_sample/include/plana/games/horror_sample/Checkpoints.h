#pragma once

// Checkpoints: picking up a key saves the game in the "checkpoint" slot (gameplay::SaveGameRequest), and a catch takes
// the round back there (Chaser.h). The save keeps the entities the prefabs mark Saved (the player character with its
// keys, memos and place, its camera, the key items, the chaser) and CheckpointResource, a small record of the doors and
// drawers: they are not saved as entities, because a kinematic mover rests where the scene puts it, so they load as
// the scene has them and horror_sample.restore_checkpoint unlocks and opens them again on the first tick of play.

#include <string_view>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/world/EntityRef.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

inline constexpr core::StringId CheckpointSlot = "checkpoint"_id;

struct CheckpointResource {
    static constexpr std::string_view ResourceName = "Checkpoint";

    bool Reached = false;
    std::vector<world::EntityRef> UnlockedDoors;
    std::vector<world::EntityRef> OpenDoors;
    std::vector<world::EntityRef> OpenDrawers;
    std::vector<world::EntityRef> EmptiedDrawers;
    // False on the first tick of a loaded scene, until the doors and drawers above are put back.
    bool Restored = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers CheckpointResource, horror_sample.restore_checkpoint (PostPhysics, before the doors and drawers are used)
// and horror_sample.save_checkpoint (PostPhysics, after keys, doors and drawers), both while Playing.
void RegisterCheckpointComponents(gameplay::GameComponentRegistrar& Components);
[[nodiscard]] core::Result<void> RegisterCheckpointSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
