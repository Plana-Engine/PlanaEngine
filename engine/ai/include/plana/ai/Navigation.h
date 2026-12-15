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

// Defined in engine/ai/src only.
struct AiWriteKey;

// Lets the entity's character (CharacterControllerComponent and CharacterMoveInputComponent) walk the navigation mesh
// when the game sends a NavigationMoveRequest.
struct NavigationAgentComponent {
    // How close to the destination counts as there.
    f32 ArriveDistanceM = 0.3f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class NavigationAgentStatus : u8 {
    // Not asked to go anywhere, or stopped (NavigationStopRequest).
    Idle,
    // On the way, or waiting for the navigation mesh to be built.
    Moving,
    Arrived,
    // The destination is off the mesh or cannot be reached from where the agent is.
    Unreachable,
};

// Where an agent is going and the way it found (runtime only, never saved): ai.follow_paths adds it and is its only
// writer.
struct NavigationAgentRuntimeComponent {
    using WriteKey = AiWriteKey;
    using RuntimeOf = NavigationAgentComponent;

    NavigationAgentStatus Status = NavigationAgentStatus::Idle;
    core::WorldPosition64 Destination{0.0, 0.0, 0.0};
    // The corners of the way, from where the agent was when it planned to the destination, and the one it heads for.
    std::vector<core::Vec3> Corners;
    u32 NextCorner = 0;
    // The navigation mesh the way was found on (NavigationService::GetMeshVersion); a rebuilt mesh plans again.
    u64 PlannedMeshVersion = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Sends Agent (an entity with NavigationAgentComponent) walking to Destination; a new request replaces the one under
// way. Taken by ai.follow_paths.
struct NavigationMoveRequest {
    world::EntityRef Agent{};
    core::WorldPosition64 Destination{0.0, 0.0, 0.0};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Stops Agent where it is. Taken by ai.follow_paths.
struct NavigationStopRequest {
    world::EntityRef Agent{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The level's navigation mesh (an engine service: rebuilt from the level's colliders whenever they change, so losing it
// changes nothing).
class NavigationService {
public:
    static constexpr std::string_view ServiceName = "NavigationService";

    // The mesh, or none while the level has no walkable static colliders.
    [[nodiscard]] const NavigationMesh* GetMesh() const noexcept {
        return Mesh ? &*Mesh : nullptr;
    }
    // Changes with every rebuild (0 before the first).
    [[nodiscard]] u64 GetMeshVersion() const noexcept {
        return MeshVersion;
    }
    // Builds the mesh again from Triangles when the colliders changed since the last build (GeometryVersion is
    // physics::PhysicsWorld::GetNavigationGeometryVersion); returns whether it built.
    [[nodiscard]] bool Update(u64 GeometryVersion, std::span<const core::Vec3> Triangles);
    // Whether the mesh was built from the colliders as they are at GeometryVersion.
    [[nodiscard]] bool IsBuiltFrom(u64 GeometryVersion) const noexcept {
        return BuiltGeometryVersion == GeometryVersion;
    }

private:
    NavigationMeshConfig Config{};
    std::optional<NavigationMesh> Mesh;
    u64 MeshVersion = 0;
    std::optional<u64> BuiltGeometryVersion;
};

// NavigationAgent, its runtime component, NavigationMoveRequest and NavigationStopRequest
// (Runtime::RegisterEngineComponents).
void RegisterNavigationTypes(world::World& TargetWorld);

// The navigation systems (AGENTS.md rule `scheduled-systems`); the runtime's stage table orders them.
//   ai.update_navmesh (PrePhysics): rebuilds the mesh when the level's colliders changed, once the level has an agent
//   ai.follow_paths (PrePhysics): takes NavigationMoveRequest and NavigationStopRequest and steers every moving agent's
//   character, before physics.sync_from_world moves it
[[nodiscard]] core::Result<void> AddNavigationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    NavigationService& Navigation
);

}  // namespace plana::ai
