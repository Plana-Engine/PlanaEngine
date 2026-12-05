#include "plana/gameplay/GameInspect.h"

#include <nlohmann/json.hpp>

#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::gameplay {

std::string EntityNameOrEmpty(const world::World& SourceWorld, world::EntityId Entity) {
    if (!Entity.IsValid() || !SourceWorld.IsAlive(Entity)) {
        return {};
    }
    const auto* EntityName = SourceWorld.TryGet<world::NameComponent>(Entity);
    return EntityName != nullptr ? EntityName->Name : std::string{};
}

nlohmann::json WorldPositionToJson(const core::WorldPosition64& Position) {
    return nlohmann::json::array({Position.X, Position.Y, Position.Z});
}

}  // namespace plana::gameplay
