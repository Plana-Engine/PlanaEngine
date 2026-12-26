#pragma once

#include <optional>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/world/Entity.h"

namespace plana::asset {
class AssetManager;
}

namespace plana::world {
class World;
}

namespace plana::runtime {

struct PlacementOverlap {
    world::EntityId Other{};
    // The shortest move along one world axis that takes the checked thing out of Other.
    core::DVec3 WayOutM{0.0, 0.0, 0.0};
};

struct FloatingInfo {
    // Not valid when nothing is under it.
    world::EntityId Below{};
    f64 HeightM = 0.0;
};

struct PlacementInfo {
    std::optional<FloatingInfo> Floating;
    // The deepest first.
    std::vector<PlacementOverlap> Overlaps;
};

// How the thing that Entity belongs to (the top of its ChildOf chain with everything under it) stands among the other
// things, measured on the triangles that are drawn. It floats when it touches nothing at all; a thing that physics
// lets fall never does. Things with a skinned model are left out, because the mesh is not in the pose it shows.
[[nodiscard]] PlacementInfo CheckPlacement(
    const world::World& SourceWorld,
    asset::AssetManager& Assets,
    world::EntityId Entity
);

}  // namespace plana::runtime
