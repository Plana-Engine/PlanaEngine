#pragma once

#include <vector>

#include "plana/core/Result.h"
#include "plana/world/Entity.h"

namespace plana::world {

class World;

// Makes in Live the change that turns the scene From into the scene To; what the game did in Live since stays. Entities
// are matched by uuid. Returns the entities whose Transform it wrote.
[[nodiscard]] core::Result<std::vector<EntityId>> ApplyWorldDifference(World& Live, const World& From, const World& To);

}  // namespace plana::world
