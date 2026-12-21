#pragma once

// Walking characters along the level's navigation mesh. A scene with a NavigationSurfaceComponent gets one mesh, built
// by navigation.build_navmesh on the first tick. Static changes need an explicit NavigationRebuildRequest.
// Kinematic bodies (including doors) stay out. An agent walks to the destination when the
// game sends a NavigationMoveRequest:
//   World.SendRequest(navigation::NavigationMoveRequest{.Agent = World.MakeRef(Chaser), .Destination = LastSeenAt});
// navigation.follow_paths finds the way and writes the character's CharacterMoveInputComponent each tick (its MoveInput
// and ReferenceYawRad; the game keeps choosing MoveSpeedMps) until it arrives; NavigationAgentRuntimeComponent says how
// it goes.

#include <memory>
#include <span>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/navigation/NavigationMesh.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::navigation {

struct NavigationWriteKey;

struct NavigationSurfaceComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NavigationObstacleComponent {
    core::Vec3 HalfExtentsM{0.5f};
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NavigationAgentComponent {
    f32 ArriveDistanceM = 0.3f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class NavigationAgentStatus : u8 {
    Idle,
    Moving,
    Arrived,
    Unreachable,
};

struct NavigationAgentRuntimeComponent {
    using WriteKey = NavigationWriteKey;
    using RuntimeOf = NavigationAgentComponent;

    NavigationAgentStatus Status = NavigationAgentStatus::Idle;
    core::WorldPosition64 Destination{0.0, 0.0, 0.0};
    std::vector<core::WorldPosition64> Corners;
    u32 NextCorner = 0;
    u64 PlannedMeshVersion = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NavigationRebuildRequest {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NavigationMoveRequest {
    world::EntityRef Agent{};
    core::WorldPosition64 Destination{0.0, 0.0, 0.0};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct NavigationStopRequest {
    world::EntityRef Agent{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class NavigationService {
public:
    static constexpr std::string_view ServiceName = "NavigationService";

    // The mesh works in float offsets from GetOrigin(), so it stays exact anywhere in a large world.
    [[nodiscard]] const NavigationMesh* TryGetMesh() const noexcept {
        return Mesh.get();
    }
    [[nodiscard]] const core::WorldPosition64& GetOrigin() const noexcept {
        return Origin;
    }
    [[nodiscard]] u64 GetMeshVersion() const noexcept {
        return MeshVersion;
    }
    [[nodiscard]] bool IsBuilt() const noexcept {
        return Built;
    }
    // Builds the scene's mesh from the level's triangles, given as offsets from InOrigin; no triangles, or none
    // walkable, leaves no mesh.
    void Build(
        const core::WorldPosition64& InOrigin,
        std::span<const core::Vec3> Triangles,
        core::JobSystem* Jobs = nullptr
    );
    // Obstacle boxes are centered on offsets from GetOrigin().
    void UpdateObstacles(std::vector<NavigationObstacle> Boxes);
    void SetCookedTiles(std::vector<u8> Bytes);
    void BeginRebuild(const core::WorldPosition64& InOrigin, std::vector<core::Vec3> Triangles, core::JobSystem& Jobs);
    void FinishRebuild(core::JobSystem& Jobs);
    // Forgets the mesh when the scene is replaced, so the next scene builds its own.
    void Reset() noexcept;

private:
    std::vector<u8> CookedTiles;
    NavigationMeshConfig Config{};
    struct PendingBuild;
    std::shared_ptr<PendingBuild> Pending;
    std::shared_ptr<const NavigationMesh> Mesh;
    core::WorldPosition64 Origin{};
    u64 MeshVersion = 0;
    bool Built = false;
};

void RegisterNavigationTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddNavigationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    NavigationService& Navigation
);

}  // namespace plana::navigation
