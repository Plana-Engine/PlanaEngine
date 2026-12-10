// world::SystemWorld, the one view every system body gets (AGENTS.md rule `scheduled-systems`): what it lets a system
// touch, how a view narrows for a helper, engine services, MakeSystem and the engine stage table.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "RuntimeWriteKey.h"
#include "TestConsoleSilence.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// An engine service the tests put in a World.
struct CounterService {
    static constexpr std::string_view ServiceName = "CounterService";
    u32 Calls = 0;
};

struct NudgeRequest {
    i32 Amount = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description =
            core::TypeBuilder<NudgeRequest>("NudgeRequest", "Test request")
                .Field("Amount", &NudgeRequest::Amount, core::FieldFlags::Default, "Payload")
                .Build();
        return Description;
    }
};

using WideWorld = world::SystemWorld<
    world::Reads<world::NameComponent, world::FixedTime>,
    world::Writes<world::TransformComponent, CounterService>,
    world::Sends<NudgeRequest>,
    world::Takes<NudgeRequest>>;
using NarrowWorld = world::SystemWorld<world::Reads<world::TransformComponent>, world::Writes<>>;
using LensWorld =
    world::SystemWorld<world::Reads<world::DepthOfFieldComponent>, world::Writes<world::DepthOfFieldRuntimeComponent>>;

template <typename ViewType, typename ComponentType>
concept CanTryGet = requires(const ViewType& View) { View.template TryGet<ComponentType>(world::EntityId{}); };
template <typename ViewType, typename RequestType>
concept CanSend = requires(const ViewType& View) { View.SendRequest(RequestType{}); };
template <typename ViewType, typename RequestType>
concept CanTake = requires(const ViewType& View) { View.template TakeRequests<RequestType>(); };
template <typename ViewType>
concept HasWorldGetter = requires(const ViewType& View) { View.GetWorld(); };

// Reads come back const, Writes mutable, anything undeclared does not compile.
static_assert(
    std::is_same_v<decltype(std::declval<WideWorld&>().TryGet<world::NameComponent>({})), const world::NameComponent*>
);
static_assert(std::is_same_v<
              decltype(std::declval<WideWorld&>().TryGet<world::TransformComponent>({})),
              world::TransformComponent*>);
static_assert(!CanTryGet<WideWorld, world::CameraComponent>);
static_assert(!HasWorldGetter<WideWorld>);
// Requests only as declared.
static_assert(CanSend<WideWorld, NudgeRequest> && CanTake<WideWorld, NudgeRequest>);
static_assert(!CanSend<NarrowWorld, NudgeRequest> && !CanTake<NarrowWorld, NudgeRequest>);
// A view narrows implicitly to a subset of its access, never the other way, and a read never becomes a write.
static_assert(std::is_convertible_v<WideWorld, NarrowWorld>);
static_assert(!std::is_convertible_v<NarrowWorld, WideWorld>);
static_assert(!std::is_convertible_v<
              world::SystemWorld<world::Reads<world::NameComponent>, world::Writes<>>,
              world::SystemWorld<world::Reads<>, world::Writes<world::NameComponent>>>);
// Engine state one module owns: the view is made only with that module's WriteKey.
static_assert(!std::is_constructible_v<LensWorld, world::World&>);
static_assert(std::is_constructible_v<LensWorld, world::World&, const runtime::RuntimeWriteKey&>);
static_assert(std::is_constructible_v<NarrowWorld, world::World&>);

void TouchNarrow(NarrowWorld World, world::EntityId Entity, f64& OutX) {
    OutX = World.TryGet<world::TransformComponent>(Entity)->Position.X;
}

}  // namespace

TEST_CASE("SystemWorld reaches declared components, services and requests", "[world][ecs][system_world]") {
    world::World Target;
    Target.RegisterComponent<world::NameComponent>();
    Target.RegisterComponent<world::TransformComponent>();
    Target.RegisterRequest<NudgeRequest>();
    CounterService Counter;
    Target.SetService(Counter);
    Target.SetResource(world::FixedTime{.Tick = 7});
    const world::EntityId Entity = Target.Spawn("mover");
    (void)Target.AddOrReplace<world::TransformComponent>(Entity);

    const WideWorld View(Target);
    View.TryGet<world::TransformComponent>(Entity)->Position.X = 2.0;
    ++View.GetResource<CounterService>().Calls;
    CHECK(&View.GetResource<CounterService>() == &Counter);
    CHECK(Counter.Calls == 1u);
    CHECK(View.GetResource<world::FixedTime>().Tick == 7u);

    // The narrowed view sees the same World.
    f64 SeenX = 0.0;
    TouchNarrow(View, Entity, SeenX);
    CHECK(SeenX == 2.0);

    u32 Visited = 0;
    View.Each<world::TransformComponent>([&](world::EntityId, world::TransformComponent& Transform) {
        Transform.Position.Y = 1.0;
        ++Visited;
    });
    CHECK(Visited == 1u);
    CHECK(Target.TryGet<world::TransformComponent>(Entity)->Position.Y == 1.0);

    View.SendRequest(NudgeRequest{.Amount = 3});
    const std::vector<NudgeRequest> Taken = View.TakeRequests<NudgeRequest>();
    REQUIRE(Taken.size() == 1u);
    CHECK(Taken[0].Amount == 3);

    // Same seed, tick, entity and salt: the same stream.
    CHECK(View.MakeTickRandom(core::Uuid{1, 2}).NextU64() == View.MakeTickRandom(core::Uuid{1, 2}).NextU64());
}

TEST_CASE("SystemWorld matches runtime components for the key holder", "[world][ecs][system_world]") {
    world::World Target;
    Target.RegisterComponent<world::DepthOfFieldComponent>();
    Target.RegisterComponent<world::DepthOfFieldRuntimeComponent>();
    const world::EntityId Camera = Target.Spawn("camera");
    (void)Target.AddOrReplace<world::DepthOfFieldComponent>(Camera);

    const LensWorld View(Target, runtime::RuntimeWrite);
    View.MatchRuntimeComponents<world::DepthOfFieldRuntimeComponent>();
    CHECK(View.TryGet<world::DepthOfFieldRuntimeComponent>(Camera) != nullptr);
    CHECK(View.RuntimeOf<world::DepthOfFieldRuntimeComponent>(Camera) != nullptr);

    REQUIRE(Target.Remove<world::DepthOfFieldComponent>(Camera));
    View.MatchRuntimeComponents<world::DepthOfFieldRuntimeComponent>();
    CHECK_FALSE(Target.Has<world::DepthOfFieldRuntimeComponent>(Camera));
}

namespace {

using CountWorld = world::SystemWorld<world::Reads<world::NameComponent>, world::Writes<CounterService>>;

void CountCall(CountWorld& World) {
    ++World.GetResource<CounterService>().Calls;
}

}  // namespace

TEST_CASE("MakeSystem declares the view's access and runs the free function", "[world][ecs][system_world]") {
    world::SystemScheduler Scheduler;
    world::World Target;
    CounterService Counter;
    Target.SetService(Counter);
    std::string Error;
    REQUIRE(Scheduler.AddSystem(
        world::MakeSystem({.Name = "test.count", .Stage = world::SystemStage::Input}, &CountCall),
        Error
    ));
    REQUIRE(Scheduler.Build(Error));
    const core::Json Systems = Scheduler.Inspect();
    const core::Json& Entry = Systems["stages"]["Input"][0];
    CHECK(Entry["reads"][0] == "Name");
    CHECK(Entry["writes"][0] == "CounterService");

    world::SystemContext Context{.TargetWorld = &Target, .Stage = world::SystemStage::Input};
    REQUIRE(Scheduler.RunStage(world::SystemStage::Input, Context));
    CHECK(Counter.Calls == 1u);
}

TEST_CASE("SystemScheduler engine order chains systems of a stage", "[world][ecs][scheduler]") {
    world::SystemScheduler Scheduler;
    std::vector<std::string> Log;
    std::string Error;
    const auto Add = [&](const std::string& Name, world::SystemStage Stage) {
        world::SystemDescription Description{.Name = Name, .Stage = Stage};
        Description.Run = [&Log, Name](world::SystemContext& /*Context*/) {
            Log.push_back(Name);
        };
        const bool Added = Scheduler.AddSystem(std::move(Description), Error);
        REQUIRE(Added);
    };
    Add("engine.c", world::SystemStage::Input);
    Add("engine.a", world::SystemStage::Input);
    Add("engine.b", world::SystemStage::Input);
    Add("engine.late", world::SystemStage::PrePhysics);

    Scheduler.SetEngineOrder({"engine.a", "engine.b", "engine.c", "engine.late"});
    REQUIRE(Scheduler.Build(Error));
    CHECK(
        Scheduler.GetStageOrder(world::SystemStage::Input) ==
        std::vector<std::string>{"engine.a", "engine.b", "engine.c"}
    );
    CHECK(Scheduler.Inspect()["engine_order"].Size() == 4u);

    const plana::test::ScopedConsoleSilence Silence;
    Scheduler.SetEngineOrder({"engine.a", "engine.missing"});
    CHECK_FALSE(Scheduler.Build(Error));
    CHECK(Error.find("engine.missing") != std::string::npos);
    Scheduler.SetEngineOrder({"engine.late", "engine.a"});
    CHECK_FALSE(Scheduler.Build(Error));
    CHECK(Error.find("later stage") != std::string::npos);
}
