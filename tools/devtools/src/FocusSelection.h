#pragma once

#include <optional>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::devtools {

struct EntityBounds {
    core::WorldPosition64 Center{0.0, 0.0, 0.0};
    f32 RadiusM = 0.0f;
};

// A sphere around every mesh the entity draws now; an entity that draws nothing gets a small sphere at its position.
[[nodiscard]] std::optional<EntityBounds> MeasureEntityBounds(runtime::Runtime& Engine, world::EntityId Entity);

}  // namespace plana::devtools
