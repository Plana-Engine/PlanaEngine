#pragma once

// Checkpoints: picking up a key saves the game in the "checkpoint" slot (gameplay::SaveGameRequest), and a catch takes
// the round back there (Chaser.h). The save keeps the entities the prefabs mark Saved (the player character with its
// keys, memos and place, its camera, the key items) and CheckpointResource, a small record of the doors and drawers:
// they are not saved as entities, because a kinematic mover rests where the scene puts it, so they load as the scene
// has them and horror_sample.restore_checkpoint unlocks and opens them again on the first tick of play.
// The chaser is not saved: it starts over at its marker (Chaser.h).

#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"

namespace plana::gameplay {
class GameComponentRegistrar;
class GameSystemRegistrar;
}  // namespace plana::gameplay

namespace plana::games::horror_sample {

inline constexpr core::StringId CheckpointSlot = "checkpoint"_id;

struct CheckpointResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    bool Reached = false;
    std::vector<world::EntityRef> UnlockedDoors;
    std::vector<world::EntityRef> OpenDoors;
    std::vector<world::EntityRef> OpenDrawers;
    std::vector<world::EntityRef> DrawersOpenedBefore;
    // False on the first tick of a loaded scene, until the doors and drawers above are put back.
    bool RestoredSinceLoad = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Registers CheckpointResource, horror_sample.restore_checkpoint (PostPhysics)
// and horror_sample.save_checkpoint (Gameplay), both while Playing.
void RegisterCheckpointComponents(gameplay::GameComponentRegistrar& Components);
void RegisterCheckpointSystems(gameplay::GameSystemRegistrar& Systems);

}  // namespace plana::games::horror_sample
