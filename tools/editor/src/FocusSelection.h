#pragma once

#include <optional>
#include <span>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::editor {

struct EntityBounds {
    core::WorldPosition64 Center{0.0, 0.0, 0.0};
    f32 RadiusM = 0.0f;
};

// A sphere around every mesh the entities draw now; one that draws nothing counts as a small sphere at its position.
// Empty when none has a position.
[[nodiscard]] std::optional<EntityBounds> MeasureEntityBounds(
    runtime::Runtime& Engine,
    std::span<const world::EntityId> Entities
);

}  // namespace plana::editor
