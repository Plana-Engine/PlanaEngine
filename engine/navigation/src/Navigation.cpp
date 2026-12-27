#include "plana/navigation/Navigation.h"

#include <optional>
#include <utility>

#include "NavigationWriteKey.h"
#include "plana/core/JobPool.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::navigation {

namespace {

// Corners stand off the walls by the agent's radius, so turning this early keeps it off them.
constexpr f32 CornerReachedM = 0.3f;

}  // namespace

const core::TypeDescriptor& NavigationSurfaceComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationSurfaceComponent>(
            "Gives the scene a navigation mesh, built from its static colliders when the scene starts"
        )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationObstacleComponent::DescribeType() {
    static const auto Descriptor = core::TypeBuilder<NavigationObstacleComponent>(
                                       "Blocks walking inside a world-axis box centered at the entity's global position"
    )
                                       .Field("HalfExtentsM", &NavigationObstacleComponent::HalfExtentsM)
                                       .Describe("World half-extents in meters, independent of rotation and scale")
                                       .AtLeast(0.0)
                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationAgentComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationAgentComponent>(
            "Walks the entity's character along the navigation mesh where a NavigationMoveRequest sends it"
        )
            .Field("ArriveDistanceM", &NavigationAgentComponent::ArriveDistanceM)
            .Describe("How close to the destination counts as there")
            .AtLeast(0.01f)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationAgentRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationAgentRuntimeComponent>(
            "Where a navigation agent is going and the way it found (runtime only)"
        )
            .Field("Status", &NavigationAgentRuntimeComponent::Status)
            .Field("Destination", &NavigationAgentRuntimeComponent::Destination)
            .Field("Corners", &NavigationAgentRuntimeComponent::Corners)
            .Field("NextCorner", &NavigationAgentRuntimeComponent::NextCorner)
            .Field("PlannedMeshVersion", &NavigationAgentRuntimeComponent::PlannedMeshVersion)
            .Field("ProgressFromM", &NavigationAgentRuntimeComponent::ProgressFromM)
            .Field("SinceProgressSec", &NavigationAgentRuntimeComponent::SinceProgressSec)
            .Field("ReplannedWhenStuck", &NavigationAgentRuntimeComponent::ReplannedWhenStuck)
            .Field("CheckedSize", &NavigationAgentRuntimeComponent::CheckedSize)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationMoveRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationMoveRequest>("Sends a navigation agent walking to a place")
            .Field("Agent", &NavigationMoveRequest::Agent)
            .Describe("Uuid of the NavigationAgent entity")
            .Field("Destination", &NavigationMoveRequest::Destination)
            .Describe("Where it walks to")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationStopRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationStopRequest>("Stops a navigation agent where it is")
            .Field("Agent", &NavigationStopRequest::Agent)
            .Describe("Uuid of the NavigationAgent entity")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NavigationRebuildRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NavigationRebuildRequest>(
            "Rebuilds changed navigation tiles from the current static colliders"
        )
            .Build();
    return Descriptor;
}

struct NavigationState::PendingBuild {
    core::WorldPosition64 Origin{};
    core::JobHandle Work;
    std::optional<core::Result<NavigationMesh>> Result;
};

void NavigationState::UpdateObstacles(std::vector<NavigationObstacle> Boxes) {
    if (!Mesh || Mesh->HasObstacles(Boxes)) {
        return;
    }
    auto Changed = Mesh->WithObstacles(std::move(Boxes));
    if (!Changed) {
        PLANA_LOG_WARN("Navigation obstacle update failed: {}", Changed.error().Message);
        return;
    }
    if (Changed->GetRebuiltTileCount() != 0) {
        ++MeshVersion;
    }
    Mesh = std::make_shared<NavigationMesh>(std::move(*Changed));
}

void NavigationState::SetCookedTiles(std::vector<u8> Bytes) {
    CookedTiles = std::move(Bytes);
}

void NavigationState::Build(
    const core::WorldPosition64& InOrigin,
    std::span<const core::Vec3> Triangles,
    core::JobPool* Jobs
) {
    const auto Cooked = std::exchange(CookedTiles, {});
    Reset();
    Built = true;
    Origin = InOrigin;
    if (Triangles.empty()) {
        PLANA_LOG_WARN("No navigation mesh: the scene has no static colliders");
        return;
    }
    core::Result<NavigationMesh> BuildResult = NavigationMesh::Build(Triangles, {}, Jobs, nullptr, Cooked);
    if (!BuildResult) {
        PLANA_LOG_WARN("No navigation mesh: {}", BuildResult.error().Message);
        return;
    }
    Mesh = std::make_shared<NavigationMesh>(std::move(*BuildResult));
}

void NavigationState::BeginRebuild(
    const core::WorldPosition64& InOrigin,
    std::vector<core::Vec3> Triangles,
    core::JobPool& Jobs
) {
    Pending = std::make_shared<PendingBuild>();
    Pending->Origin = InOrigin;
    const std::shared_ptr<const NavigationMesh> MeshAtSameOrigin = InOrigin == Origin ? Mesh : nullptr;
    Pending->Work = Jobs.Dispatch([Output = Pending, MeshAtSameOrigin, Input = std::move(Triangles), &Jobs] {
        Output->Result.emplace(NavigationMesh::Build(Input, {}, &Jobs, MeshAtSameOrigin.get()));
    });
}

void NavigationState::FinishRebuild(core::JobPool& Jobs) {
    if (!Pending) {
        return;
    }
    const auto FinishedBuild = std::exchange(Pending, nullptr);
    Jobs.Wait(FinishedBuild->Work);
    if (!FinishedBuild->Result) {
        return;
    }
    const auto& BuildResult = *FinishedBuild->Result;
    if (!BuildResult) {
        const bool NothingWalkableLeft = BuildResult.error().Code == core::ErrorCode::InvalidData;
        PLANA_LOG_WARN(
            "Navigation rebuild: {}; {}",
            BuildResult.error().Message,
            NothingWalkableLeft ? "the scene has no navigation mesh now" : "the old navigation mesh stays"
        );
        if (!NothingWalkableLeft) {
            return;
        }
        Mesh.reset();
    } else {
        if (Mesh && FinishedBuild->Origin == Origin && BuildResult->ReusesStaticTilesOf(*Mesh)) {
            return;
        }
        Mesh = std::shared_ptr<const NavigationMesh>(FinishedBuild, &*BuildResult);
        Origin = FinishedBuild->Origin;
    }
    ++MeshVersion;
}

void NavigationState::Reset() noexcept {
    ++MeshVersion;
    CookedTiles.clear();
    Pending.reset();
    Mesh.reset();
    Origin = {};
    Built = false;
}

void RegisterNavigationTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<NavigationSurfaceComponent>();
    TargetWorld.RegisterComponent<NavigationObstacleComponent>();
    TargetWorld.RegisterComponent<NavigationAgentComponent>();
    TargetWorld.RegisterComponent<NavigationAgentRuntimeComponent>();
    TargetWorld.RegisterRequest<NavigationRebuildRequest>();
    TargetWorld.RegisterRequest<NavigationMoveRequest>();
    TargetWorld.RegisterRequest<NavigationStopRequest>();
    TargetWorld.SetResource(NavigationState{});
}

namespace {

[[nodiscard]] core::Vec3 ToMeshSpace(const NavigationState& Navigation, const core::WorldPosition64& Position) {
    return core::Vec3{Position.OffsetFrom(Navigation.GetOrigin())};
}

using BuildNavigationMeshWorld = world::SystemWorld<
    world::Reads<
        physics::PhysicsWorld,
        NavigationSurfaceComponent,
        NavigationObstacleComponent,
        world::GlobalTransformComponent>,
    world::Writes<NavigationState, core::JobPool>,
    world::Sends<>,
    world::Takes<NavigationRebuildRequest>>;

using FollowPathsWorld = world::SystemWorld<
    world::Reads<
        world::FixedTime,
        NavigationSurfaceComponent,
        NavigationAgentComponent,
        world::GlobalTransformComponent,
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        NavigationState>,
    world::Writes<NavigationAgentRuntimeComponent, physics::CharacterMoveInputComponent>,
    world::Sends<>,
    world::Takes<NavigationMoveRequest, NavigationStopRequest>>;

void BuildNavigationMesh(BuildNavigationMeshWorld& World) {
    NavigationState& Navigation = World.GetResource<NavigationState>();
    const bool Rebuild = !World.TakeRequests<NavigationRebuildRequest>().empty();
    if (!World.Find<NavigationSurfaceComponent>().IsValid()) {
        if (Navigation.IsBuilt()) {
            Navigation.Reset();
        }
        return;
    }
    auto& Jobs = World.GetResource<core::JobPool>();
    Navigation.FinishRebuild(Jobs);
    if (!Navigation.IsBuilt() || Rebuild) {
        physics::NavigationGeometry Level = World.GetResource<physics::PhysicsWorld>().CollectNavigationGeometry();
        if (Navigation.IsBuilt()) {
            Navigation.BeginRebuild(Level.Origin, std::move(Level.Triangles), Jobs);
        } else {
            Navigation.Build(Level.Origin, Level.Triangles, &Jobs);
        }
    }
    std::vector<NavigationObstacle> Boxes;
    World.Each<NavigationObstacleComponent, world::GlobalTransformComponent>(
        [&](world::EntityId,
            const NavigationObstacleComponent& Obstacle,
            const world::GlobalTransformComponent& Place) {
            Boxes.push_back({.Center = ToMeshSpace(Navigation, Place.Position), .HalfExtents = Obstacle.HalfExtentsM});
        }
    );
    Navigation.UpdateObstacles(std::move(Boxes));
}

template <typename RequestType>
world::EntityId FindAgent(FollowPathsWorld& World, const RequestType& Request, std::string_view RequestName) {
    const world::EntityId Agent = World.Resolve(Request.Agent);
    if (World.TryGet<NavigationAgentComponent>(Agent) == nullptr) {
        PLANA_LOG_WARN("{} dropped: entity {} is not a NavigationAgent", RequestName, Request.Agent.Id.ToString());
        return {};
    }
    return Agent;
}

void WarnIfTooLarge(const FollowPathsWorld& World, world::EntityId Entity) {
    const auto* const Character = World.TryGet<physics::CharacterControllerComponent>(Entity);
    if (Character == nullptr) {
        return;
    }
    constexpr f32 RoundingM = 0.01f;
    const NavigationMeshConfig Walker;
    const f32 HeightM = 2.0f * (Character->StandingCylinderHalfHeightM + Character->CapsuleRadiusM);
    if (Character->CapsuleRadiusM > Walker.AgentRadiusM + RoundingM || HeightM > Walker.AgentHeightM + RoundingM) {
        PLANA_LOG_WARN(
            "NavigationAgent {} (radius {:.2f} m, height {:.2f} m) is larger than what the navigation mesh is made for "
            "({:.2f} m, {:.2f} m) and can get stuck in narrow places",
            World.GetUuid(Entity).ToString(),
            Character->CapsuleRadiusM,
            HeightM,
            Walker.AgentRadiusM,
            Walker.AgentHeightM
        );
    }
}

void Halt(physics::CharacterMoveInputComponent* MoveInput) {
    if (MoveInput != nullptr) {
        MoveInput->MoveInput = core::Vec2{0.0f, 0.0f};
    }
}

[[nodiscard]] core::Vec2 GroundOffset(const core::WorldPosition64& From, const core::WorldPosition64& To) {
    const core::Vec3 Offset{To.OffsetFrom(From)};
    return {Offset.x, Offset.z};
}

void RestartProgress(NavigationAgentRuntimeComponent& Agent, f32 ToCornerM) {
    Agent.ProgressFromM = ToCornerM;
    Agent.SinceProgressSec = 0.0f;
}

// Whether the agent walks but has come no nearer to its next corner for a while, as against a locked door, which the
// mesh knows nothing of.
[[nodiscard]] bool IsStuck(NavigationAgentRuntimeComponent& Agent, f32 ToCornerM, f32 MoveSpeedMps, f32 DeltaSec) {
    constexpr f32 StuckAfterSec = 1.0f;
    constexpr f32 LeastProgressFraction = 0.1f;  // of what the asked speed would cover in that time
    if (MoveSpeedMps <= 0.0f) {
        RestartProgress(Agent, ToCornerM);
        return false;
    }
    if (Agent.ProgressFromM - ToCornerM >= MoveSpeedMps * StuckAfterSec * LeastProgressFraction) {
        RestartProgress(Agent, ToCornerM);
        Agent.ReplannedWhenStuck = false;
        return false;
    }
    Agent.SinceProgressSec += DeltaSec;
    return Agent.SinceProgressSec >= StuckAfterSec;
}

// A ragdoll, or a character a cutscene moves, does not walk and so is not stuck either.
[[nodiscard]] bool WalksByItself(const physics::CharacterControllerRuntimeComponent* Character) {
    return Character == nullptr ||
        (Character->State != physics::CharacterMovementState::Ragdoll &&
         Character->State != physics::CharacterMovementState::RecoveringFromRagdoll &&
         Character->State != physics::CharacterMovementState::ExternalControl);
}

void Steer(
    NavigationAgentRuntimeComponent& Agent,
    const NavigationAgentComponent& Settings,
    const NavigationState& Navigation,
    const NavigationMesh& Mesh,
    const core::WorldPosition64& Position,
    physics::CharacterMoveInputComponent* MoveInput,
    bool Walks,
    f32 DeltaSec
) {
    bool NewCorner = false;
    if (Agent.PlannedMeshVersion != Navigation.GetMeshVersion()) {
        Agent.PlannedMeshVersion = Navigation.GetMeshVersion();
        Agent.Corners.clear();
        for (const core::Vec3& Corner :
             Mesh.FindPath(ToMeshSpace(Navigation, Position), ToMeshSpace(Navigation, Agent.Destination))) {
            Agent.Corners.push_back(Navigation.GetOrigin().Translated(Corner));
        }
        Agent.NextCorner = 1;
        if (Agent.Corners.empty()) {
            Agent.Status = NavigationAgentStatus::Unreachable;
            Halt(MoveInput);
            return;
        }
        NewCorner = true;
    }
    while (Agent.NextCorner < Agent.Corners.size() &&
           glm::length(GroundOffset(Position, Agent.Corners[Agent.NextCorner])) <=
               (Agent.NextCorner + 1u == Agent.Corners.size() ? Settings.ArriveDistanceM : CornerReachedM)) {
        ++Agent.NextCorner;
        NewCorner = true;
    }
    if (Agent.NextCorner >= Agent.Corners.size()) {
        Agent.Status = NavigationAgentStatus::Arrived;
        Halt(MoveInput);
        return;
    }
    if (MoveInput == nullptr) {
        return;
    }
    const core::Vec2 Offset = GroundOffset(Position, Agent.Corners[Agent.NextCorner]);
    const f32 ToCornerM = glm::length(Offset);
    if (NewCorner || !Walks) {
        RestartProgress(Agent, ToCornerM);
    }
    if (IsStuck(Agent, ToCornerM, MoveInput->MoveSpeedMps, DeltaSec)) {
        if (Agent.ReplannedWhenStuck) {
            Agent.Status = NavigationAgentStatus::Unreachable;
            Halt(MoveInput);
            return;
        }
        Agent.ReplannedWhenStuck = true;
        Agent.PlannedMeshVersion.reset();
    }
    const core::Vec3 Direction = glm::normalize(core::Vec3{Offset.x, 0.0f, Offset.y});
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
    const NavigationState& Navigation = World.GetResource<NavigationState>();
    const f32 DeltaSec = World.GetResource<world::FixedTime>().DeltaSec;
    const bool WaitsForFirstBuild = World.Find<NavigationSurfaceComponent>().IsValid() && !Navigation.IsBuilt();
    World.Each<NavigationAgentComponent, NavigationAgentRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const NavigationAgentComponent& Settings,
            NavigationAgentRuntimeComponent& Agent,
            const world::GlobalTransformComponent& Place) {
            if (World.IsSteeredElsewhere(Entity)) {
                return;
            }
            auto* MoveInput = World.TryGet<physics::CharacterMoveInputComponent>(Entity);
            for (const auto& [Target, Move] : Moves) {
                if (Target == Entity) {
                    Agent.Status = NavigationAgentStatus::Moving;
                    Agent.Destination = Move.Destination;
                    Agent.Corners.clear();
                    Agent.PlannedMeshVersion.reset();
                    Agent.ReplannedWhenStuck = false;
                    if (!std::exchange(Agent.CheckedSize, true)) {
                        WarnIfTooLarge(World, Entity);
                    }
                }
            }
            for (const world::EntityId Target : Stops) {
                if (Target == Entity) {
                    Agent.Status = NavigationAgentStatus::Idle;
                    Agent.Corners.clear();
                    Halt(MoveInput);
                }
            }
            if (Agent.Status == NavigationAgentStatus::Unreachable &&
                Agent.PlannedMeshVersion != Navigation.GetMeshVersion()) {
                Agent.Status = NavigationAgentStatus::Moving;
                Agent.ReplannedWhenStuck = false;
            }
            if (Agent.Status != NavigationAgentStatus::Moving) {
                return;
            }
            const NavigationMesh* Mesh = Navigation.TryGetMesh();
            if (Mesh == nullptr) {
                if (!WaitsForFirstBuild) {
                    Agent.Status = NavigationAgentStatus::Unreachable;
                }
                Halt(MoveInput);
                return;
            }
            Steer(
                Agent,
                Settings,
                Navigation,
                *Mesh,
                Place.Position,
                MoveInput,
                WalksByItself(World.TryGet<physics::CharacterControllerRuntimeComponent>(Entity)),
                DeltaSec
            );
        }
    );
}

}  // namespace

core::Result<void> AddNavigationSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystems({
        world::MakeSystem(
            {.Name = "navigation.build_navmesh",
             .Stage = world::SystemStage::Physics,
             .Before = {"physics.step", "world.sync_transforms"},
             .InPause = world::WhilePaused::RunsInAnyPause},
            &BuildNavigationMesh,
            NavigationWrite
        ),
        world::MakeSystem(
            {.Name = "navigation.follow_paths",
             .Stage = world::SystemStage::PrePhysics,
             .WritesOnly =
                 {.OnlyWith = world::Access<NavigationAgentComponent>(), .Order = world::ScopeOrder::BeforeOthers}},
            &FollowPaths,
            NavigationWrite
        ),
    });
}

}  // namespace plana::navigation
