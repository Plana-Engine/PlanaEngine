#include "plana/ai/Navigation.h"

#include <utility>

#include "AiWriteKey.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::ai {

const core::TypeDescriptor& NavigationAgentComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationAgentComponent>(
            "NavigationAgent",
            "Walks the entity's character along the navigation mesh where a NavigationMoveRequest sends it"
        )
            .Field(
                "ArriveDistanceM",
                &NavigationAgentComponent::ArriveDistanceM,
                core::FieldFlags::Default,
                "How close to the destination counts as there"
            )
            .AtLeast(0.01f)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationAgentRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationAgentRuntimeComponent>(
            "NavigationAgentRuntime",
            "Where a navigation agent is going and the way it found (runtime only)"
        )
            .MarkRuntimeOnly()
            .EnumField("Status", &NavigationAgentRuntimeComponent::Status, Telemetry)
            .Field("Destination", &NavigationAgentRuntimeComponent::Destination, Telemetry)
            .Field("Corners", &NavigationAgentRuntimeComponent::Corners, Telemetry)
            .Field("NextCorner", &NavigationAgentRuntimeComponent::NextCorner, Telemetry)
            .Field("PlannedMeshVersion", &NavigationAgentRuntimeComponent::PlannedMeshVersion, Telemetry)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationMoveRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationMoveRequest>("NavigationMoveRequest", "Sends a navigation agent walking to a place")
            .Field(
                "Agent",
                &NavigationMoveRequest::Agent,
                core::FieldFlags::Default,
                "Uuid of the NavigationAgent entity"
            )
            .Field("Destination", &NavigationMoveRequest::Destination, core::FieldFlags::Default, "Where it walks to")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationStopRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationStopRequest>("NavigationStopRequest", "Stops a navigation agent where it is")
            .Field(
                "Agent",
                &NavigationStopRequest::Agent,
                core::FieldFlags::Default,
                "Uuid of the NavigationAgent entity"
            )
            .Build();
    return Descriptor;
}

bool NavigationService::Update(u64 GeometryVersion, std::span<const core::Vec3> Triangles) {
    if (IsBuiltFrom(GeometryVersion)) {
        return false;
    }
    BuiltGeometryVersion = GeometryVersion;
    ++MeshVersion;
    Mesh.reset();
    if (Triangles.empty()) {
        return true;
    }
    core::Result<NavigationMesh> Built = NavigationMesh::Build(Triangles, Config);
    if (!Built) {
        PLANA_LOG_WARN(Ai, "No navigation mesh: {}", Built.error().Message);
        return true;
    }
    Mesh = std::move(*Built);
    return true;
}

void RegisterNavigationTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<NavigationAgentComponent>();
    TargetWorld.RegisterComponent<NavigationAgentRuntimeComponent>();
    TargetWorld.RegisterRequest<NavigationMoveRequest>();
    TargetWorld.RegisterRequest<NavigationStopRequest>();
}

namespace {

using UpdateNavigationMeshWorld = world::SystemWorld<
    world::Reads<physics::PhysicsWorld, NavigationAgentComponent>,
    world::Writes<NavigationService>,
    world::Sends<>,
    world::Takes<>>;

using FollowPathsWorld = world::SystemWorld<
    world::Reads<NavigationAgentComponent, world::GlobalTransformComponent, NavigationService>,
    world::Writes<NavigationAgentRuntimeComponent, physics::CharacterMoveInputComponent>,
    world::Sends<>,
    world::Takes<NavigationMoveRequest, NavigationStopRequest>>;

// Builds the mesh only for a level with agents, so scenes without any pay nothing.
void UpdateNavigationMesh(UpdateNavigationMeshWorld& World) {
    bool HasAgents = false;
    World.Each<NavigationAgentComponent>([&](world::EntityId /*Entity*/, const NavigationAgentComponent& /*Agent*/) {
        HasAgents = true;
    });
    if (!HasAgents) {
        return;
    }
    const physics::PhysicsWorld& Physics = World.GetResource<physics::PhysicsWorld>();
    NavigationService& Navigation = World.GetResource<NavigationService>();
    const u64 GeometryVersion = Physics.GetStaticGeometryVersion();
    if (!Navigation.IsBuiltFrom(GeometryVersion)) {
        (void)Navigation.Update(GeometryVersion, Physics.CollectStaticTriangles());
    }
}

// The agent named by a request, or an invalid id (with a warning) when it is gone or is no NavigationAgent.
template <typename RequestType>
world::EntityId FindAgent(FollowPathsWorld& World, const RequestType& Request, std::string_view RequestName) {
    const world::EntityId Agent = World.Resolve(Request.Agent);
    if (World.TryGet<NavigationAgentComponent>(Agent) == nullptr) {
        PLANA_LOG_WARN(Ai, "{} dropped: entity {} is not a NavigationAgent", RequestName, Request.Agent.Id.ToString());
        return {};
    }
    return Agent;
}

void Halt(physics::CharacterMoveInputComponent* MoveInput) {
    if (MoveInput != nullptr) {
        MoveInput->MoveInput = core::Vec2{0.0f, 0.0f};
    }
}

// Heads the character toward the next corner, or stops it at the destination.
void Steer(
    NavigationAgentRuntimeComponent& Agent,
    const NavigationAgentComponent& Settings,
    const NavigationMesh& Mesh,
    u64 MeshVersion,
    const core::Vec3& Position,
    physics::CharacterMoveInputComponent* MoveInput
) {
    if (Agent.PlannedMeshVersion != MeshVersion) {
        Agent.PlannedMeshVersion = MeshVersion;
        Agent.Corners = Mesh.FindPath(Position, core::Vec3{Agent.Destination.ToDVec3()});
        Agent.NextCorner = 1;
        if (Agent.Corners.empty()) {
            Agent.Status = NavigationAgentStatus::Unreachable;
            Halt(MoveInput);
            return;
        }
    }
    while (Agent.NextCorner < Agent.Corners.size()) {
        const core::Vec3 Offset = Agent.Corners[Agent.NextCorner] - Position;
        const f32 Across = glm::length(core::Vec2{Offset.x, Offset.z});
        const bool IsLast = Agent.NextCorner + 1 == Agent.Corners.size();
        if (Across > Settings.ArriveDistanceM) {
            break;
        }
        if (IsLast) {
            Agent.NextCorner = static_cast<u32>(Agent.Corners.size());
            break;
        }
        ++Agent.NextCorner;
    }
    if (Agent.NextCorner >= Agent.Corners.size()) {
        Agent.Status = NavigationAgentStatus::Arrived;
        Halt(MoveInput);
        return;
    }
    if (MoveInput == nullptr) {
        return;
    }
    const core::Vec3 Offset = Agent.Corners[Agent.NextCorner] - Position;
    const core::Vec3 Direction = glm::normalize(core::Vec3{Offset.x, 0.0f, Offset.z});
    // MoveInput is (right, forward) of ReferenceYawRad; yaw 0 faces core::Axis::Forward.
    MoveInput->ReferenceYawRad = core::Radians{0.0f};
    MoveInput->MoveInput = core::Vec2{glm::dot(Direction, core::Axis::Right), glm::dot(Direction, core::Axis::Forward)};
}

void FollowPaths(FollowPathsWorld& World) {
    std::vector<std::pair<world::EntityId, NavigationMoveRequest>> Moves;
    for (const NavigationMoveRequest& Move : World.TakeRequests<NavigationMoveRequest>()) {
        if (const world::EntityId Agent = FindAgent(World, Move, "NavigationMoveRequest"); Agent.IsValid()) {
            Moves.emplace_back(Agent, Move);
        }
    }
    std::vector<world::EntityId> Stops;
    for (const NavigationStopRequest& Stop : World.TakeRequests<NavigationStopRequest>()) {
        if (const world::EntityId Agent = FindAgent(World, Stop, "NavigationStopRequest"); Agent.IsValid()) {
            Stops.push_back(Agent);
        }
    }
    const NavigationService& Navigation = World.GetResource<NavigationService>();
    World.Each<NavigationAgentComponent, NavigationAgentRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const NavigationAgentComponent& Settings,
            NavigationAgentRuntimeComponent& Agent,
            const world::GlobalTransformComponent& Place) {
            auto* MoveInput = World.TryGet<physics::CharacterMoveInputComponent>(Entity);
            // The last request of a tick for an agent wins.
            for (const auto& [Target, Move] : Moves) {
                if (Target == Entity) {
                    Agent.Status = NavigationAgentStatus::Moving;
                    Agent.Destination = Move.Destination;
                    Agent.Corners.clear();
                    Agent.PlannedMeshVersion = 0;
                }
            }
            for (const world::EntityId Target : Stops) {
                if (Target == Entity) {
                    Agent.Status = NavigationAgentStatus::Idle;
                    Agent.Corners.clear();
                    Halt(MoveInput);
                }
            }
            if (Agent.Status != NavigationAgentStatus::Moving) {
                return;
            }
            const NavigationMesh* Mesh = Navigation.GetMesh();
            if (Mesh == nullptr) {
                // No mesh yet: wait where it is.
                Halt(MoveInput);
                return;
            }
            Steer(Agent, Settings, *Mesh, Navigation.GetMeshVersion(), core::Vec3{Place.Position.ToDVec3()}, MoveInput);
        }
    );
}

}  // namespace

core::Result<void> AddNavigationSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    NavigationService& Navigation
) {
    TargetWorld.SetService(Navigation);
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "ai.update_navmesh", .Stage = world::SystemStage::PrePhysics},
                &UpdateNavigationMesh
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem({.Name = "ai.follow_paths", .Stage = world::SystemStage::PrePhysics}, &FollowPaths, AiWrite)
    );
}

}  // namespace plana::ai
