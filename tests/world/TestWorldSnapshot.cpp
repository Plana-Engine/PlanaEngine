#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/Particles.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct ScoreResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    u32 Points = 0;
    std::vector<std::string> Log;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ScoreResource>("Test score")
                                                           .Field("Points", &ScoreResource::Points)
                                                           .Field("Log", &ScoreResource::Log)
                                                           .Build();
        return Descriptor;
    }
};

// Stands for a third-party library that keeps its own state.
struct LibraryService {
    static constexpr std::string_view ServiceName = "Library";
    u32 Steps = 0;
    bool Refuses = false;

    [[nodiscard]] core::Result<u32> CaptureSnapshot() const {
        if (Refuses) {
            return core::Fail(core::ErrorCode::Refused, "test");
        }
        return Steps;
    }
    [[nodiscard]] core::Result<void> RestoreSnapshot(const u32& Saved) {
        Steps = Saved;
        return {};
    }
};

struct CachingService {
    static constexpr std::string_view ServiceName = "Caching";
};

struct PictureService {
    static constexpr std::string_view ServiceName = "Picture";
    static constexpr bool OutsideSimulation = true;
};

static_assert(world::WritableService<LibraryService>);
static_assert(world::WritableService<PictureService>);
static_assert(!world::WritableService<CachingService>);

struct LaterResource {
    u32 Value = 0;
};

struct EarlierResource {
    u32 Value = 0;
};

[[nodiscard]] core::Json DescribeWorld(const world::World& Source) {
    core::Json Entities = core::Json::MakeArray();
    for (const world::EntityId Entity : Source.GetAliveEntitiesSorted()) {
        core::Json Entry = Source.SerializeEntity(Entity, core::FieldFilter::All);
        Entry["index"] = Entity.Index;
        Entry["generation"] = Entity.Generation;
        Entities.PushBack(std::move(Entry));
    }
    return Entities;
}

}  // namespace

TEST_CASE("A World snapshot puts back entities, components, resources and requests", "[world][snapshot]") {
    world::World World;
    runtime::Runtime::RegisterEngineComponents(World);
    World.RegisterGameResource<ScoreResource>();
    World.RegisterRequest<world::ParticleBurstRequest>();

    const world::EntityId Kept = World.Spawn("Kept");
    World.AddOrReplace<world::TransformComponent>(Kept, world::TransformComponent{.Position = {1.0, 2.0, 3.0}});
    const world::EntityId Gone = World.Spawn("Gone");
    World.AddOrReplace<world::TransformComponent>(Gone);
    const world::EntityId Freed = World.Spawn("Freed");
    REQUIRE(World.IsAlive(Freed));
    World.Despawn(Freed);
    World.TryGetResource<ScoreResource>()->Points = 7;
    World.TryGetResource<ScoreResource>()->Log = {"start"};
    World.SendRequest(world::ParticleBurstRequest{});
    World.SetResource(EarlierResource{.Value = 5});
    const core::Json Before = DescribeWorld(World);

    core::Result<world::World::Snapshot> Saved = World.CaptureSnapshot();
    REQUIRE(Saved.has_value());

    const world::EntityId FirstSpawned = World.Spawn("Spawned");
    const core::Uuid FirstUuid = World.GetUuid(FirstSpawned);
    World.AddOrReplace<world::TransformComponent>(FirstSpawned);
    REQUIRE(World.IsAlive(Gone));
    World.Despawn(Gone);
    World.AddOrReplace<world::TransformComponent>(Kept, world::TransformComponent{.Position = {9.0, 9.0, 9.0}});
    World.AddOrReplace<world::VisibilityComponent>(Kept);
    World.TryGetResource<ScoreResource>()->Points = 99;
    World.TryGetResource<ScoreResource>()->Log.emplace_back("hit");
    World.SetResource(LaterResource{.Value = 3});
    World.RemoveResource<EarlierResource>();
    CHECK(World.TakeRequests<world::ParticleBurstRequest>().size() == 1u);

    REQUIRE(World.RestoreSnapshot(*Saved));
    CHECK(DescribeWorld(World) == Before);
    CHECK(World.IsAlive(Gone));
    CHECK_FALSE(World.IsAlive(FirstSpawned));
    CHECK(World.TryGetResource<ScoreResource>()->Points == 7u);
    CHECK(World.TryGetResource<ScoreResource>()->Log == std::vector<std::string>{"start"});
    CHECK_FALSE(World.HasResource<LaterResource>());
    REQUIRE(World.TryGetResource<EarlierResource>() != nullptr);
    CHECK(World.TryGetResource<EarlierResource>()->Value == 5u);
    CHECK(World.TakeRequests<world::ParticleBurstRequest>().size() == 1u);

    const world::EntityId Again = World.Spawn("Spawned");
    CHECK(Again == FirstSpawned);
    CHECK(World.GetUuid(Again) == FirstUuid);

    REQUIRE(World.RestoreSnapshot(*Saved));
    CHECK(DescribeWorld(World) == Before);
}

TEST_CASE("A World snapshot includes a service that keeps a library's state", "[world][snapshot]") {
    LibraryService Library{.Steps = 3u};
    world::World World;
    World.SetService(Library);
    const core::Result<world::World::Snapshot> Saved = World.CaptureSnapshot();
    REQUIRE(Saved);
    Library.Steps = 9u;
    REQUIRE(World.RestoreSnapshot(*Saved));
    CHECK(Library.Steps == 3u);

    Library.Refuses = true;
    CHECK_FALSE(World.CaptureSnapshot());
    World.RemoveResource<LibraryService>();
    CHECK(World.CaptureSnapshot());
}

TEST_CASE("A World snapshot is refused across a component registration or with commands waiting", "[world][snapshot]") {
    world::World World;
    runtime::Runtime::RegisterEngineComponents(World);
    const world::EntityId Entity = World.Spawn("Entity");

    World.GetCommands().Despawn(Entity);
    CHECK_FALSE(World.CaptureSnapshot().has_value());
    World.ApplyCommands();

    core::Result<world::World::Snapshot> Saved = World.CaptureSnapshot();
    REQUIRE(Saved.has_value());
    world::World Other;
    CHECK_FALSE(Other.RestoreSnapshot(*Saved).has_value());
}

TEST_CASE("A World snapshot tells a tuning's readers only when the restore changed it", "[world][snapshot]") {
    world::World World;
    World.RegisterTuning<world::DebugDrawParams>();
    REQUIRE(World.PatchTuning(world::DebugDrawParams::TuningName, core::Json{{"cameras", true}}));
    core::Result<world::World::Snapshot> Saved = World.CaptureSnapshot();
    REQUIRE(Saved.has_value());
    const u64 Kept = World.GetTuningRevision<world::DebugDrawParams>();

    REQUIRE(World.RestoreSnapshot(*Saved));
    CHECK(World.GetTuningRevision<world::DebugDrawParams>() == Kept);

    REQUIRE(World.PatchTuning(world::DebugDrawParams::TuningName, core::Json{{"cameras", false}}));
    const u64 Edited = World.GetTuningRevision<world::DebugDrawParams>();
    REQUIRE(World.RestoreSnapshot(*Saved));
    CHECK(World.GetTuning<world::DebugDrawParams>().Cameras);
    CHECK(World.GetTuningRevision<world::DebugDrawParams>() > Edited);
}
