#pragma once

#include "plana/runtime/EntityBounds.h"

namespace plana::world {
class World;
}

namespace plana::runtime {

// Lights, a floor and a camera around an asset that is open by itself. They are spawned at runtime, so no save ever
// holds them; the light is left out when the asset brings its own.
void SpawnPreviewStage(world::World& TargetWorld, const EntityBounds& Subject);

}  // namespace plana::runtime
