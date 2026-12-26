#pragma once

#include <optional>
#include <span>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"

namespace plana::asset {
class AssetManager;
}

namespace plana::world {
class World;
}

namespace plana::runtime {

struct EntityBounds {
    core::DVec3 Min{0.0, 0.0, 0.0};
    core::DVec3 Max{0.0, 0.0, 0.0};

    [[nodiscard]] core::DVec3 GetCenter() const noexcept {
        return (Min + Max) * 0.5;
    }
    [[nodiscard]] f64 GetRadiusM() const noexcept;
    [[nodiscard]] EntityBounds JoinedWith(const EntityBounds& Other) const noexcept {
        return {.Min = glm::min(Min, Other.Min), .Max = glm::max(Max, Other.Max)};
    }
};

// The world box around every visible mesh of the entities, skinned ones in their bind pose; loads meshes that are not
// loaded yet. A mesh that cannot be read counts as a 1 m box, and so does the first entity with a position when none
// has a mesh.
[[nodiscard]] std::optional<EntityBounds> MeasureEntityBounds(
    const world::World& SourceWorld,
    asset::AssetManager& Assets,
    std::span<const world::EntityId> Entities
);

// Where a camera with this field of view sees the whole box, from FromDirection's side of it.
[[nodiscard]] world::TransformComponent FrameBounds(
    const EntityBounds& Bounds,
    const core::DVec3& FromDirection,
    core::Degrees FovY
);

}  // namespace plana::runtime
