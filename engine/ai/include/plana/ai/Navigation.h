#pragma once

// Walking characters along the level's navigation mesh. A scene with a NavigationSurfaceComponent gets one mesh, built
// by ai.build_navmesh once, on the first tick the surface exists after the scene starts, from the level's static
// colliders (physics::PhysicsWorld::CollectNavigationTriangles: doors and other kinematic bodies stay out). Nothing
// rebuilds it during play, so opening a door or spawning a collider costs no frame time; loading, reloading or
// replaying the scene builds it again. Every entity with NavigationAgentComponent walks its character there when the
// game sends a NavigationMoveRequest:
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

struct NavigationSurfaceComponent {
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
    [[nodiscard]] bool IsBuilt() const noexcept {
        return Built;
    }
    // Builds the scene's mesh from the level's triangles; no triangles, or none walkable, leaves no mesh.
    void Build(std::span<const core::Vec3> Triangles);
    // Forgets the mesh when the scene is replaced, so the next scene builds its own.
    void Reset() noexcept;

private:
    NavigationMeshConfig Config{};
    std::optional<NavigationMesh> Mesh;
    u64 MeshVersion = 0;
    bool Built = false;
};

void RegisterNavigationTypes(world::World& TargetWorld);

[[nodiscard]] core::Result<void> AddNavigationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    NavigationService& Navigation
);

}  // namespace plana::ai
