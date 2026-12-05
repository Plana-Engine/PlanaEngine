#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>

#include "plana/core/Math.h"
#include "plana/world/Entity.h"

namespace plana::world {
class World;
}

// Small helpers for IGameModule::Inspect output, shared by every game module.
namespace plana::gameplay {

// The entity's Name component, or "" when the entity is invalid, dead or unnamed.
[[nodiscard]] std::string EntityNameOrEmpty(const world::World& SourceWorld, world::EntityId Entity);

// [x, y, z] in meters.
[[nodiscard]] nlohmann::json WorldPositionToJson(const core::WorldPosition64& Position);

}  // namespace plana::gameplay
