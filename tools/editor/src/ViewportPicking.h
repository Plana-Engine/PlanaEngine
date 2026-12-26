#pragma once

#include <optional>
#include <span>
#include <vector>

#include "ViewportView.h"
#include "plana/world/Entity.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::editor {

struct SurfaceHit {
    world::EntityId Entity{};
    f32 DistanceM = 0.0f;
};

// The first drawn surface the ray hits, the preview stage's too, that is not one of Passed.
[[nodiscard]] std::optional<SurfaceHit> FindSurfaceAlongRay(
    runtime::Runtime& Engine,
    const WorldRay& Ray,
    std::span<const world::EntityId> Passed = {}
);

// The entities whose drawn mesh the ray hits, as posed now, the nearest first. The preview stage around an open prefab
// is passed through.
[[nodiscard]] std::vector<world::EntityId> ListEntitiesAlongRay(runtime::Runtime& Engine, const WorldRay& Ray);

// The entities standing in the box on screen, each part of a prefab instance as the whole instance.
[[nodiscard]] std::vector<world::EntityId> ListEntitiesInBox(
    runtime::Runtime& Engine,
    const ViewportView& View,
    core::Vec2 Corner,
    core::Vec2 OtherCorner
);

// A click on part of a prefab instance selects the whole instance first, and the part itself when the instance or one
// of its parts is already selected.
[[nodiscard]] world::EntityId ChooseClicked(const world::World& World, world::EntityId Hit, world::EntityId Selected);

}  // namespace plana::editor
