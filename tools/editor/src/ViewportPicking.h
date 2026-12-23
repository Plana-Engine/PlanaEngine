#pragma once

#include "ViewportView.h"
#include "plana/world/Entity.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::editor {

// The entity whose drawn mesh the ray hits first, as posed now; invalid when it hits none. The
// preview stage around an open prefab is passed through.
[[nodiscard]] world::EntityId FindEntityAlongRay(runtime::Runtime& Engine, const WorldRay& Ray);

// A click on part of a prefab instance selects the whole instance first, and the part itself when the instance or one
// of its parts is already selected.
[[nodiscard]] world::EntityId ChooseClicked(const world::World& World, world::EntityId Hit, world::EntityId Selected);

}  // namespace plana::editor
