#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

#include "plana/asset/SeaShoreMap.h"
#include "plana/asset/WaterFlowMap.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/water/WaterComponents.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorldFwd.h"

namespace plana::asset {
class AssetManager;
}  // namespace plana::asset

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::water {

// The baked files of rivers and beaches, each read once.
class WaterService {
public:
    static constexpr std::string_view ServiceName = "WaterService";
    static constexpr bool OutsideSimulation = true;

    struct River {
        std::shared_ptr<const asset::WaterFlowMap> Flow;
        std::shared_ptr<const asset::RiverBanks> Banks;
    };

    WaterService(const platform::VirtualFileSystem& InFiles, const asset::AssetManager& InAssets) noexcept
        : Files(&InFiles)
        , Assets(&InAssets) {}

    // Logs an error and gives nulls when the file cannot be read.
    [[nodiscard]] River Load(const core::WaterFlowPath& Flow);
    [[nodiscard]] std::shared_ptr<const asset::SeaShoreMap> Load(const core::SeaShorePath& Shore);

private:
    void ForgetOldFiles();

    const platform::VirtualFileSystem* Files;
    const asset::AssetManager* Assets;
    u64 ManifestRevision = 0;
    std::unordered_map<std::string, River> Rivers;
    std::unordered_map<std::string, std::shared_ptr<const asset::SeaShoreMap>> Shores;
};

struct WaterInfo {
    world::EntityId Water{};
    core::WorldPosition64 Surface{};  // the point of the surface above or below the position asked for
    f32 DepthM = 0.0f;
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 Normal = core::Axis::Up;
    bool HasWaves = false;  // the surface goes up and down
    f32 Breaking = 0.0f;  // how hard the water breaks up here, 0 to 1
};

// A system that asks for water lists these in its Reads<>.
using WaterWorld = world::SystemWorld<
    world::Reads<
        RiverRuntimeComponent,
        StillWaterComponent,
        SeaComponent,
        SeaRuntimeComponent,
        SeaShoreRuntimeComponent,
        world::GlobalTransformComponent>,
    world::Writes<>,
    world::Sends<>,
    world::Takes<>>;

// The water above or below the position, empty over dry ground and below the bottom of the water. Where waters lie over
// each other, the one whose surface is nearest.
[[nodiscard]] std::optional<WaterInfo> FindWater(const WaterWorld& World, const core::WorldPosition64& Position);

void RegisterWaterTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddWaterSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    WaterService& Water
);

[[nodiscard]] core::Result<void> AddWaterContactSystems(world::SystemScheduler& Systems, world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddWaterSpraySystems(world::SystemScheduler& Systems, world::World& TargetWorld);

}  // namespace plana::water
