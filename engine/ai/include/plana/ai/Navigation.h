#pragma once

// Walking characters along the level's navigation mesh. The runtime keeps one mesh built from the level's colliders
// (physics::PhysicsWorld::CollectNavigationTriangles: closed doors stay out, open ones are walked around;
// ai.update_navmesh rebuilds it whenever they change), and every entity
// with NavigationAgentComponent walks its character there when the game sends a NavigationMoveRequest:
//   World.SendRequest(ai::NavigationMoveRequest{.Agent = World.MakeRef(Chaser), .Destination = LastSeenAt});
// ai.follow_paths finds the way and writes the character's CharacterMoveInputComponent each tick (its MoveInput and
// ReferenceYawRad; the game keeps choosing MoveSpeedMps) until it arrives; NavigationAgentRuntimeComponent says how it
// goes.

#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include "plana/ai/NavigationMesh.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::ai {

struct AiWriteKey;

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
    using WriteKey = AiWriteKey;
    using RuntimeOf = NavigationAgentComponent;

    NavigationAgentStatus Status = NavigationAgentStatus::Idle;
    core::WorldPosition64 Destination{0.0, 0.0, 0.0};
    std::vector<core::Vec3> Corners;
    u32 NextCorner = 0;
    u64 PlannedMeshVersion = 0;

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

    [[nodiscard]] const NavigationMesh* GetMesh() const noexcept {
        return Mesh ? &*Mesh : nullptr;
    }
    [[nodiscard]] u64 GetMeshVersion() const noexcept {
        return MeshVersion;
    }
    [[nodiscard]] bool Update(u64 GeometryVersion, std::span<const core::Vec3> Triangles);
    [[nodiscard]] bool IsBuiltFrom(u64 GeometryVersion) const noexcept {
        return BuiltGeometryVersion == GeometryVersion;
    }

private:
    NavigationMeshConfig Config{};
    std::optional<NavigationMesh> Mesh;
    u64 MeshVersion = 0;
    std::optional<u64> BuiltGeometryVersion;
};

void RegisterNavigationTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddNavigationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    NavigationService& Navigation
);

}  // namespace plana::ai
