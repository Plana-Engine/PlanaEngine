#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "RenderExtractWriteKey.h"
#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "plana/core/Assert.h"
#include "plana/core/Reflection.h"
#include "plana/core/ScopeExit.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct CounterService {
    static constexpr std::string_view ServiceName = "CounterService";
    static constexpr bool OutsideSimulation = true;
    u32 Calls = 0;
};

struct NudgeRequest {
    i32 Amount = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Description = core::TypeBuilder<NudgeRequest>("Test request")
                                                            .Field("Amount", &NudgeRequest::Amount)
                                                            .Describe("Payload")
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

static_assert(std::is_same_v<
              decltype(std::declval<WideWorld&>().TryGet<world::NameComponent>(world::EntityId{})),
              const world::NameComponent*>);
static_assert(std::is_same_v<
              decltype(std::declval<WideWorld&>().TryGet<world::TransformComponent>(world::EntityId{})),
              const world::TransformComponent*>);
template <typename ViewType, typename ComponentType>
concept CanSet = requires(ViewType& View, ComponentType Value) { View.Set(world::EntityId{}, Value); };

static_assert(std::same_as<
              decltype(std::declval<world::World&>().Get<world::TransformComponent>(world::EntityId{})),
              const world::TransformComponent&>);
static_assert(std::same_as<
              decltype(std::declval<WideWorld&>().Get<world::TransformComponent>(world::EntityId{})),
              const world::TransformComponent&>);
static_assert(CanSet<WideWorld, world::TransformComponent>);
static_assert(!CanSet<NarrowWorld, world::TransformComponent>);
static_assert(!CanSet<world::World, world::BoneSocketRuntimeComponent>);
static_assert(!CanSet<WideWorld, world::NameComponent>);
static_assert(std::same_as<
              decltype(std::declval<world::World&>().GetOrAdd<world::ChildOfComponent>(world::EntityId{})),
              const world::ChildOfComponent&>);
static_assert(std::same_as<
              decltype(std::declval<world::World&>().AddOrReplace<world::VisibilityComponent>(world::EntityId{})),
              const world::VisibilityComponent&>);
static_assert(std::same_as<
              decltype(std::declval<world::World&>().FindPool<world::TransformComponent>()),
              const world::ComponentPool<world::TransformComponent>*>);
static_assert(
    std::same_as<decltype(std::declval<world::World&>().FindPoolByName("Transform")), const world::IComponentPool*>
);
static_assert(!CanTryGet<WideWorld, world::CameraComponent>);
static_assert(!HasWorldGetter<WideWorld>);
static_assert(CanSend<WideWorld, NudgeRequest> && CanTake<WideWorld, NudgeRequest>);
static_assert(!CanSend<NarrowWorld, NudgeRequest> && !CanTake<NarrowWorld, NudgeRequest>);
static_assert(std::is_convertible_v<WideWorld, NarrowWorld>);
static_assert(!std::is_convertible_v<NarrowWorld, WideWorld>);
static_assert(!std::is_convertible_v<
              world::SystemWorld<world::Reads<world::NameComponent>, world::Writes<>>,
              world::SystemWorld<world::Reads<>, world::Writes<world::NameComponent>>>);
static_assert(!std::is_constructible_v<LensWorld, world::World&>);
static_assert(std::is_constructible_v<LensWorld, world::World&, const render_extract::RenderExtractWriteKey&>);
static_assert(std::is_constructible_v<NarrowWorld, world::World&>);

void TouchNarrow(NarrowWorld World, world::EntityId Entity, f64& OutX) {
    OutX = World.Get<world::TransformComponent>(Entity).Position.X;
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
    Target.AddOrReplace<world::TransformComponent>(Entity);

    const WideWorld View(Target);
    {
        auto Edited = View.Get<world::TransformComponent>(Entity);
        Edited.Position.X = 2.0;
        View.Set(Entity, Edited);
    }
    ++View.GetResource<CounterService>().Calls;
    CHECK(&View.GetResource<CounterService>() == &Counter);
    CHECK(Counter.Calls == 1u);
    CHECK(View.GetResource<world::FixedTime>().Tick == 7u);

    f64 SeenX = 0.0;
    TouchNarrow(View, Entity, SeenX);
    CHECK(SeenX == 2.0);

    u32 Visited = 0;
    View.Each<world::TransformComponent>([&](world::EntityId Current, auto& Stored) {
        static_assert(std::is_const_v<std::remove_reference_t<decltype(Stored)>>);
        auto Transform = Stored;
        Transform.Position.Y = 1.0;
        View.Set(Current, Transform);
        ++Visited;
    });
    CHECK(Visited == 1u);
    CHECK(Target.Get<world::TransformComponent>(Entity).Position.Y == 1.0);

    View.SendRequest(NudgeRequest{.Amount = 3});
    const std::vector<NudgeRequest> Taken = View.TakeRequests<NudgeRequest>();
    REQUIRE(Taken.size() == 1u);
    CHECK(Taken[0].Amount == 3);

    CHECK(View.MakeTickRandom(core::Uuid{1, 2}).NextU64() == View.MakeTickRandom(core::Uuid{1, 2}).NextU64());
}

TEST_CASE("SystemWorld reaches the runtime component of the key holder", "[world][ecs][system_world]") {
    world::World Target;
    Target.RegisterComponent<world::DepthOfFieldRuntimeComponent>();
    const world::EntityId Camera = Target.Spawn("camera");
    const world::EntityId Bare = Target.Spawn("bare");
    Target.AddOrReplace<world::DepthOfFieldComponent>(Camera);

    const LensWorld View(Target, render_extract::RenderExtractWrite);
    CHECK(View.TryGetOrAddRuntime<world::DepthOfFieldRuntimeComponent>(Camera) != nullptr);
    CHECK(View.TryGetOrAddRuntime<world::DepthOfFieldRuntimeComponent>(Bare) == nullptr);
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
    REQUIRE(
        Scheduler.AddSystem(world::MakeSystem({.Name = "test.count", .Stage = world::SystemStage::Input}, &CountCall))
    );
    REQUIRE(Scheduler.Build());
    const core::Json Systems = Scheduler.Inspect();
    const core::Json& Entry = Systems["stages"]["Input"][0];
    CHECK(Entry["reads"][0] == "Name");
    CHECK(Entry["writes"][0] == "CounterService");

    world::SystemContext Context{.TargetWorld = &Target, .Stage = world::SystemStage::Input};
    REQUIRE(Scheduler.RunStage(world::SystemStage::Input, Context));
    CHECK(Counter.Calls == 1u);
}

namespace {

using LensEditWorld = world::SystemWorld<world::Reads<>, world::Writes<world::DepthOfFieldComponent>>;
template <typename ViewType, typename ComponentType>
concept CanQueueInsert =
    requires(const ViewType& View) { View.GetCommands().Insert(world::EntityId{}, ComponentType{}); };
template <typename ComponentType>
concept CanQueueOnCommands = requires(world::Commands& Queue) { Queue.Insert(world::EntityId{}, ComponentType{}); };

static_assert(CanQueueInsert<LensEditWorld, world::DepthOfFieldComponent>);
static_assert(!CanQueueInsert<LensEditWorld, world::CameraComponent>);
static_assert(!CanQueueOnCommands<world::DepthOfFieldRuntimeComponent>);
static_assert(!CanQueueOnCommands<world::TagComponent>);

}  // namespace

TEST_CASE("Commands insert and remove components at the sync point with their engine state", "[world][ecs][commands]") {
    world::World Target;
    Target.RegisterComponent<world::DepthOfFieldRuntimeComponent>();
    const world::EntityId Camera = Target.Spawn("camera");
    Target.AddOrReplace<world::TransformComponent>(Camera);
    Target.AddOrReplace<world::CameraComponent>(Camera);

    const LensEditWorld View(Target);
    world::DepthOfFieldComponent Lens{};
    Lens.FocusDistanceM = 5.0f;
    View.GetCommands().Insert(Camera, Lens);
    CHECK_FALSE(Target.Has<world::DepthOfFieldComponent>(Camera));

    Target.ApplyCommands();
    REQUIRE(Target.Has<world::DepthOfFieldComponent>(Camera));
    CHECK(Target.Get<world::DepthOfFieldComponent>(Camera).FocusDistanceM == 5.0f);
    CHECK(Target.Has<world::DepthOfFieldRuntimeComponent>(Camera));

    View.GetCommands().Remove<world::DepthOfFieldComponent>(Camera);
    Target.ApplyCommands();
    CHECK_FALSE(Target.Has<world::DepthOfFieldComponent>(Camera));
    CHECK_FALSE(Target.Has<world::DepthOfFieldRuntimeComponent>(Camera));

    Target.GetCommands().Insert(Camera, world::DepthOfFieldComponent{});
    Target.GetCommands().Remove<world::DepthOfFieldComponent>(Camera);
    Target.GetCommands().Remove<world::CameraComponent>(Camera);
    Target.ApplyCommands();
    CHECK_FALSE(Target.Has<world::CameraComponent>(Camera));

    const world::EntityId Gone = Target.Spawn("gone");
    Target.GetCommands().Insert(Gone, world::TransformComponent{});
    REQUIRE(Target.IsAlive(Gone));
    Target.Despawn(Gone);
    Target.ApplyCommands();
    CHECK_FALSE(Target.IsAlive(Gone));
}

TEST_CASE("Component rule checks notice a transfer with unchanged pool sizes", "[world][ecs]") {
    world::World Target;
    const auto Camera = Target.Spawn("camera");
    const auto Other = Target.Spawn("other");
    Target.AddOrReplace<world::TransformComponent>(Camera);
    Target.AddOrReplace<world::CameraComponent>(Camera);
    Target.AddOrReplace<world::ProjectionComponent>(Camera);
    REQUIRE(Target.RecheckComponentRules().empty());

    Target.Remove<world::ProjectionComponent>(Camera);
    Target.AddOrReplace<world::ProjectionComponent>(Other);
    CHECK(Target.RecheckComponentRules().find("Projection needs Camera") != std::string::npos);
    Target.Set(Camera, world::TransformComponent{.Position = {1.0, 0.0, 0.0}});
    CHECK(Target.RecheckComponentRules().empty());

    Target.Remove<world::ProjectionComponent>(Other);
    Target.AddOrReplace<world::ProjectionComponent>(Camera);
    CHECK(Target.RecheckComponentRules().empty());
}

TEST_CASE("Interleaved commands preserve first appearance and each entity's edit order", "[world][ecs][commands]") {
    world::World Target;
    const auto First = Target.Spawn("first");
    const auto Second = Target.Spawn("second");
    auto& Queue = Target.GetCommands();
    Queue.Insert(Second, world::ProjectionComponent{});
    Queue.Insert(First, world::TransformComponent{.Position = {1.0, 0.0, 0.0}});
    Queue.Insert(Second, world::CameraComponent{});
    Queue.Remove<world::TransformComponent>(First);
    Queue.Insert(Second, world::TransformComponent{});
    Queue.Insert(First, world::TransformComponent{.Position = {2.0, 0.0, 0.0}});
    Target.ApplyCommands();

    REQUIRE(Target.Has<world::ProjectionComponent>(Second));
    CHECK(Target.Get<world::TransformComponent>(First).Position.X == 2.0);
    const auto Entities = Target.RegisterComponent<world::TransformComponent>().GetDenseEntities();
    REQUIRE(Entities.size() == 2);
    CHECK(Entities[0] == Second);
    CHECK(Entities[1] == First);
}

TEST_CASE("Queued edits distinguish a reused slot from its former occupant", "[world][ecs][commands]") {
    world::World Target;
    const auto Gone = Target.Spawn("gone");
    Target.GetCommands().Insert(Gone, world::TransformComponent{});
    REQUIRE(Target.IsAlive(Gone));
    Target.Despawn(Gone);
    const auto Live = Target.Spawn("live");
    REQUIRE(Live.Index == Gone.Index);
    REQUIRE(Live.Generation != Gone.Generation);
    Target.GetCommands().Insert(Live, world::TransformComponent{.Position = {3.0, 0.0, 0.0}});
    Target.ApplyCommands();
    REQUIRE(Target.Has<world::TransformComponent>(Live));
    CHECK(Target.Get<world::TransformComponent>(Live).Position.X == 3.0);
}

TEST_CASE("A component that is not there is reported with its entity and the caller's line", "[world][ecs]") {
    std::vector<std::string> Messages;
    std::vector<std::string> Files;
    core::SetAssertionHandler([&](const core::AssertionInfo& Info) {
        Messages.emplace_back(Info.Message);
        Files.emplace_back(Info.Location.file_name());
        return core::AssertionAction::Ignore;
    });
    const core::ScopeExit RestoreHandler([] {
        core::ResetAssertionHandler();
    });
    world::World Target;
    const world::EntityId Hero = Target.Spawn("Hero");
    const world::EntityId Gone = Target.Spawn("Gone");
    Target.Despawn(Gone);
    Target.Set(Hero, world::TransformComponent{});
    Target.Set(Gone, world::TransformComponent{});
    Target.Set(world::EntityId{}, world::TransformComponent{});
    REQUIRE(Messages.size() == 3u);
    CHECK(Messages[0] == "entity 'Hero' (" + Target.GetUuid(Hero).ToString() + ") has no Transform");
    CHECK(Messages[1].find("Transform was asked of an entity that is gone") == 0u);
    CHECK(Messages[2].find("Transform was asked of no entity") == 0u);
    for (const std::string& File : Files) {
        CHECK(File.find("TestSystemWorld.cpp") != std::string::npos);
    }
}

TEST_CASE("Commands edits that break the component rules change nothing and fail an assert", "[world][ecs][commands]") {
#if !defined(NDEBUG)
    std::vector<std::string> Messages;
    core::SetAssertionHandler([&Messages](const core::AssertionInfo& Info) {
        Messages.emplace_back(Info.Message);
        return core::AssertionAction::Ignore;
    });
    const core::ScopeExit RestoreHandler([] {
        core::ResetAssertionHandler();
    });
#endif
    const test::ScopedConsoleSilence Silence;
    world::World Target;
    const world::EntityId Lonely = Target.Spawn("lonely");
    const auto Valid = Target.Spawn("valid");
    Target.GetCommands().Insert(Lonely, world::TransformComponent{});
    Target.GetCommands().Insert(Valid, world::TransformComponent{});
    Target.GetCommands().Insert(Lonely, world::DepthOfFieldComponent{});
    Target.ApplyCommands();
    CHECK(Target.Has<world::TransformComponent>(Valid));
    CHECK_FALSE(Target.Has<world::DepthOfFieldComponent>(Lonely));
    CHECK_FALSE(Target.Has<world::TransformComponent>(Lonely));
#if !defined(NDEBUG)
    REQUIRE(Messages.size() == 1);
    CHECK(Messages[0].find("DepthOfField needs Camera") != std::string::npos);
#endif
}

namespace {

template <typename SelfType>
[[nodiscard]] const core::TypeDescriptor& DescribeEmptyType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<SelfType>("Test type").Build();
    return Descriptor;
}

namespace engine_side {

struct NameClashComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashComponent>();
    }
};
struct NameClashResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashResource>();
    }
};
struct NameClashParams {
    static constexpr std::string_view TuningName = "name_clash";
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashParams>();
    }
};
struct NameClashRequest {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashRequest>();
    }
};

}  // namespace engine_side

namespace game_side {

struct NameClashComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashComponent>();
    }
};
struct NameClashResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashResource>();
    }
};
struct NameClashParams {
    static constexpr std::string_view TuningName = "name_clash";
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashParams>();
    }
};
struct NameClashRequest {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        return DescribeEmptyType<NameClashRequest>();
    }
};

}  // namespace game_side

}  // namespace

TEST_CASE("A game type with the name of an engine type is refused in every build", "[world][ecs][guardrails]") {
    std::vector<std::string> Messages;
    core::SetAssertionHandler([&Messages](const core::AssertionInfo& Info) {
        Messages.emplace_back(Info.Message);
        return core::AssertionAction::Ignore;
    });
    const core::ScopeExit RestoreHandler([] {
        core::ResetAssertionHandler();
    });
    const test::ScopedConsoleSilence Silence;

    world::World Target;
    Target.RegisterComponent<engine_side::NameClashComponent>();
    Target.RegisterGameResource<engine_side::NameClashResource>();
    Target.RegisterTuning<engine_side::NameClashParams>();
    Target.RegisterRequest<engine_side::NameClashRequest>();
    REQUIRE(Messages.empty());

    Target.RegisterComponent<game_side::NameClashComponent>();
    Target.RegisterGameResource<game_side::NameClashResource>();
    Target.RegisterTuning<game_side::NameClashParams>();
    Target.RegisterRequest<game_side::NameClashRequest>();
    REQUIRE(Messages.size() == 4u);
    CHECK(Messages[0].starts_with("component name 'NameClash' "));
    CHECK(Messages[1].starts_with("game resource name 'NameClash' "));
    CHECK(Messages[2].starts_with("tuning name 'name_clash' "));
    CHECK(Messages[3].starts_with("request or message name 'NameClashRequest' "));
}

TEST_CASE("An unregistered game component is not found, even when an engine component has its name", "[world][ecs]") {
    world::World Target;
    Target.RegisterComponent<engine_side::NameClashComponent>();
    const world::EntityId Entity = Target.Spawn("holder");
    Target.AddOrReplace<engine_side::NameClashComponent>(Entity);

    CHECK(Target.TryGet<engine_side::NameClashComponent>(Entity) != nullptr);
    CHECK(Target.TryGet<game_side::NameClashComponent>(Entity) == nullptr);
}

TEST_CASE("A structural change inside Each is caught in every build", "[world]") {
    world::World World;
    World.RegisterComponent<world::NameComponent>();
    const world::EntityId Only = World.Spawn("Only");
    i32 Failures = 0;
    core::SetAssertionHandler([&Failures](const core::AssertionInfo&) {
        ++Failures;
        return core::AssertionAction::Ignore;
    });
    std::as_const(World).Each<world::NameComponent>([&](world::EntityId Entity, const world::NameComponent&) {
        CHECK(Entity == Only);
        World.ApplyCommands();  // nothing waits, so going on is harmless
    });
    core::ResetAssertionHandler();
    CHECK(Failures == 1);
}
