#pragma once

#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/asset/SeaShoreMap.h"
#include "plana/asset/WaterFlowMap.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/water/SeaWaves.h"
#include "plana/water/ShoreWaves.h"
#include "plana/world/Components.h"
#include "plana/world/Entity.h"
#include "plana/world/SystemSchedulerFwd.h"
#include "plana/world/SystemWorldFwd.h"

namespace plana::asset {
class AssetManager;
}  // namespace plana::asset

namespace plana::core {
class JobSystem;
}  // namespace plana::core

namespace plana::platform {
class VirtualFileSystem;
}  // namespace plana::platform

namespace plana::world {
class World;
struct FixedTime;
}  // namespace plana::world

namespace plana::water {

// Running water baked by the cooker over a terrain model; the entity stands where that terrain stands.
struct RiverComponent {
    core::WaterFlowPath Flow;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// A beach the waves of the sea run up, baked by the cooker over a terrain model; the entity stands where that terrain
// stands. The sea has one beach: the first of the scene.
struct SeaShoreComponent {
    core::SeaShorePath Shore;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Water that does not run. Its surface is a rectangle around the entity's origin.
struct StillWaterComponent {
    core::Vec2 HalfExtentsXzM{5.0f, 5.0f};
    f32 DepthM = 2.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class WaterService {
public:
    static constexpr std::string_view ServiceName = "WaterService";
    static constexpr bool OutsideSimulation = true;

    WaterService(const platform::VirtualFileSystem& InFiles, const asset::AssetManager& InAssets) noexcept
        : Files(&InFiles)
        , Assets(&InAssets) {}

    // Reads the flow unless it is here already. Logs an error when it cannot be read.
    void Load(const core::WaterFlowPath& Flow);
    // nullptr when the flow is not loaded.
    [[nodiscard]] const asset::WaterFlowMap* FindFlow(const core::WaterFlowPath& Flow) const;
    [[nodiscard]] std::shared_ptr<const asset::RiverBanks> FindBanks(const core::WaterFlowPath& Flow) const;

    void Load(const core::SeaShorePath& Shore);
    // nullptr when the shore is not loaded.
    [[nodiscard]] std::shared_ptr<const asset::SeaShoreMap> FindShore(const core::SeaShorePath& Shore) const;

    // Works out the waves of a sea at a time, unless they are here already.
    void MoveSea(world::EntityId Entity, const SeaComponent& Sea, const world::FixedTime& Time, core::JobSystem& Jobs);
    void ForgetSeasExcept(std::span<const world::EntityId> Entities);
    // nullptr until the sea has moved once.
    [[nodiscard]] const SeaSurface* FindSeaSurface(world::EntityId Entity) const;
    // The surface one tick earlier. nullptr when the sea was not there or time jumped.
    [[nodiscard]] const SeaSurface* FindSeaSurfaceTickBefore(world::EntityId Entity) const;
    [[nodiscard]] const ShoreWaveTrain* FindShoreWaves(world::EntityId Sea) const;

private:
    struct MovingSea {
        SeaComponent Sea;
        SeaWaves Waves;
        ShoreWaveTrain ShoreWaves;
        SeaSurface Surface;
        std::optional<SeaSurface> TickBefore;
    };

    struct LoadedFlow {
        asset::WaterFlowMap Map;
        std::shared_ptr<const asset::RiverBanks> Banks;
    };

    void ForgetOldFiles();

    const platform::VirtualFileSystem* Files;
    const asset::AssetManager* Assets;
    u64 ManifestRevision = 0;
    std::unordered_map<std::string, std::optional<LoadedFlow>> Flows;  // empty: could not be read
    std::unordered_map<std::string, std::shared_ptr<const asset::SeaShoreMap>> Shores;
    std::map<world::EntityId, MovingSea> Seas;
};

struct WaterInfo {
    world::EntityId Water{};
    core::WorldPosition64 Surface{};  // the point of the surface above or below the position asked for
    f32 DepthM = 0.0f;
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec3 Normal = core::Axis::Up;
    bool HasWaves = false;  // the surface goes up and down
};

// A system that asks for water lists these in its Reads<>.
using WaterWorld = world::SystemWorld<
    world::Reads<
        RiverComponent,
        StillWaterComponent,
        SeaComponent,
        SeaShoreComponent,
        world::GlobalTransformComponent,
        WaterService>,
    world::Writes<>,
    world::Sends<>,
    world::Takes<>>;

struct Beach {
    std::shared_ptr<const asset::SeaShoreMap> Map;
    world::GlobalTransformComponent Place;
};

using BeachWorld = world::SystemWorld<
    world::Reads<SeaShoreComponent, world::GlobalTransformComponent, WaterService>,
    world::Writes<>,
    world::Sends<>,
    world::Takes<>>;

// The beach of the sea. Empty when the scene has none.
[[nodiscard]] std::optional<Beach> FindBeach(const BeachWorld& World);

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

}  // namespace plana::water
