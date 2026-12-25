#pragma once

#include <memory>
#include <optional>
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
    std::optional<u64> PlannedMeshVersion;
    f32 ProgressFromM = 0.0f;  // distance to the next corner when it last came nearer
    f32 SinceProgressSec = 0.0f;
    bool ReplannedWhenStuck = false;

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

// The navigation mesh a tick plans on, for rewind keyframes; the meshes are never changed in place, so this shares
// them.
struct NavigationSnapshot {
    std::vector<u8> CookedTiles;
    std::shared_ptr<const NavigationMesh> Mesh;
    core::WorldPosition64 Origin{};
    u64 MeshVersion = 0;
    bool Built = false;
};

class NavigationService {
public:
    static constexpr std::string_view ServiceName = "NavigationService";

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
    void Build(
        const core::WorldPosition64& InOrigin,
        std::span<const core::Vec3> Triangles,
        core::JobSystem* Jobs = nullptr
    );
    void UpdateObstacles(std::vector<NavigationObstacle> Boxes);
    void SetCookedTiles(std::vector<u8> Bytes);
    void BeginRebuild(const core::WorldPosition64& InOrigin, std::vector<core::Vec3> Triangles, core::JobSystem& Jobs);
    void FinishRebuild(core::JobSystem& Jobs);
    void Reset() noexcept;
    [[nodiscard]] core::Result<NavigationSnapshot> CaptureSnapshot() const;
    void RestoreSnapshot(const NavigationSnapshot& Snapshot);

private:
    std::vector<u8> CookedTiles;
    const NavigationMeshConfig Config{};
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
