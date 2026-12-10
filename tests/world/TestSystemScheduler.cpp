#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Types.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemSchedulerImpl.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

// A message the scheduler tests write and read.
struct BumpMessage {
    static constexpr std::string_view MessageName = "BumpMessage";
    plana::i32 Strength = 0;
};

// A World resource the scheduler tests declare in Reads/Writes.
struct StepClock {
    static constexpr std::string_view ResourceName = "StepClock";
    plana::u64 Ticks = 0;
    plana::f64 ElapsedSec = 0.0;
};

}  // namespace

// In a named namespace: explicitly instantiating the scheduler over a stage enum with internal linkage leaves its
// unused members as unused internal functions (GCC -Wunused-function).
namespace scheduler_test {

// The stages of another kind of World (the UI world's shape): every stage runs per frame and may change structure.
enum class PanelStage : plana::u8 {
    Layout = 0,
    Draw = 1,
};

[[nodiscard]] constexpr plana::world::StageRules DescribeStage(PanelStage Stage) noexcept {
    switch (Stage) {
        case PanelStage::Layout:
        case PanelStage::Draw:
            return plana::world::StageRules{.Clock = plana::world::StageClock::Frame, .ChangesStructure = true};
    }
    return plana::world::StageRules{};
}

}  // namespace scheduler_test

namespace {

using scheduler_test::PanelStage;

using PanelWorld =
    plana::world::SystemWorld<plana::world::Reads<plana::world::TransformComponent>, plana::world::Writes<>>;

plana::i32 PanelRuns = 0;

void CountPanels(PanelWorld& World) {
    World.Each<plana::world::TransformComponent>([](plana::world::EntityId, const plana::world::TransformComponent&) {
        ++PanelRuns;
    });
}

using plana::world::SystemContext;
using plana::world::SystemDescription;
using plana::world::SystemScheduler;
using plana::world::SystemStage;

SystemDescription MakeLoggingSystem(
    const std::string& Name,
    SystemStage Stage,
    std::vector<std::string>& Log,
    std::vector<std::string> After = {},
    std::vector<std::string> Before = {}
) {
    SystemDescription Description{};
    Description.Name = Name;
    Description.Stage = Stage;
    Description.After = std::move(After);
    Description.Before = std::move(Before);
    Description.Run = [&Log, Name](SystemContext& /*Context*/) {
        Log.push_back(Name);
    };
    return Description;
}

struct PlayOnce {
    plana::i32 Value = 0;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Description =
            plana::core::TypeBuilder<PlayOnce>("PlayOnce", "Test request")
                .Field("Value", &PlayOnce::Value, plana::core::FieldFlags::Default, "Payload")
                .Build();
        return Description;
    }
};

}  // namespace

TEST_CASE("SystemScheduler orders systems by After/Before with registration-order ties", "[world][ecs][scheduler]") {
    SystemScheduler Scheduler;
    std::vector<std::string> Log;
    std::string Error;

    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.c", SystemStage::PrePhysics, Log, {"game.a"}), Error));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.b", SystemStage::PrePhysics, Log), Error));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.a", SystemStage::PrePhysics, Log), Error));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.d", SystemStage::PrePhysics, Log, {}, {"game.b"}), Error));
    // Cross-stage constraints that agree with the stage order are already satisfied.
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("engine.input", SystemStage::Input, Log, {}, {"game.c"}), Error));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("engine.anim", SystemStage::Animation, Log, {"game.d"}), Error));

    REQUIRE(Scheduler.Build(Error));
    CHECK(Scheduler.IsBuilt());
    // Ties go to the earliest registered ready system: a (c waits on a), then c, then d (b waits on d), then b.
    CHECK(
        Scheduler.GetStageOrder(SystemStage::PrePhysics) ==
        std::vector<std::string>{"game.a", "game.c", "game.d", "game.b"}
    );

    SystemContext Context{};
    for (const SystemStage Stage : {SystemStage::Input, SystemStage::PrePhysics, SystemStage::Animation}) {
        REQUIRE(Scheduler.RunStage(Stage, Context));
        CHECK(Context.Stage == Stage);
    }
    CHECK(Log == std::vector<std::string>{"engine.input", "game.a", "game.c", "game.d", "game.b", "engine.anim"});
}

TEST_CASE("SystemScheduler rejects invalid registrations and unbuildable schedules", "[world][ecs][scheduler]") {
    std::vector<std::string> Log;
    std::string Error;

    SECTION("duplicate, empty name and missing Run are rejected at AddSystem") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.one", SystemStage::Input, Log), Error));
        CHECK_FALSE(Scheduler.AddSystem(MakeLoggingSystem("a.one", SystemStage::Animation, Log), Error));
        CHECK(Error.find("already registered") != std::string::npos);
        CHECK_FALSE(Scheduler.AddSystem(MakeLoggingSystem("", SystemStage::Input, Log), Error));
        SystemDescription NoRun{};
        NoRun.Name = "a.no_run";
        CHECK_FALSE(Scheduler.AddSystem(NoRun, Error));
        CHECK(Scheduler.GetSystemCount() == 1);
    }

    SECTION("unknown references fail the build and RunStage runs nothing") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.one", SystemStage::Input, Log, {"a.typo"}), Error));
        CHECK_FALSE(Scheduler.Build(Error));
        CHECK(Error.find("a.typo") != std::string::npos);
        SystemContext Context{};
        CHECK_FALSE(Scheduler.RunStage(SystemStage::Input, Context));
        CHECK(Log.empty());
        CHECK(Scheduler.Inspect().StringOr("build_error").find("a.typo") != std::string::npos);
    }

    SECTION("cross-stage contradictions fail the build") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.early", SystemStage::Input, Log, {"a.late"}), Error));
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.late", SystemStage::Animation, Log), Error));
        CHECK_FALSE(Scheduler.Build(Error));
        CHECK(Error.find("later stage") != std::string::npos);
    }

    SECTION("cycles fail the build and name the systems involved") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.x", SystemStage::Physics, Log, {"a.y"}), Error));
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.y", SystemStage::Physics, Log, {"a.x"}), Error));
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.free", SystemStage::Physics, Log), Error));
        CHECK_FALSE(Scheduler.Build(Error));
        CHECK(Error.find("cycle") != std::string::npos);
        CHECK(Error.find("a.x") != std::string::npos);
        CHECK(Error.find("a.y") != std::string::npos);
        CHECK(Error.find("a.free") == std::string::npos);
    }

    SECTION("self references fail the build") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.self", SystemStage::Input, Log, {}, {"a.self"}), Error));
        CHECK_FALSE(Scheduler.Build(Error));
    }
}

TEST_CASE("SystemScheduler enable, removal and structural edits during a run", "[world][ecs][scheduler]") {
    SystemScheduler Scheduler;
    std::vector<std::string> Log;
    std::string Error;

    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("engine.one", SystemStage::Input, Log), Error));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.one", SystemStage::Input, Log), Error));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.two", SystemStage::Input, Log), Error));

    bool AddRejected = false;
    bool RemoveRejected = false;
    SystemDescription Mutator{};
    Mutator.Name = "engine.mutator";
    Mutator.Stage = SystemStage::Input;
    Mutator.Run = [&](SystemContext& /*Context*/) {
        std::string InnerError;
        AddRejected = !Scheduler.AddSystem(MakeLoggingSystem("late.add", SystemStage::Input, Log), InnerError);
        RemoveRejected = !Scheduler.RemoveSystem("engine.one");
        CHECK(Scheduler.IsRunning());
        SystemContext Nested{};
        CHECK_FALSE(Scheduler.RunStage(SystemStage::Animation, Nested));
    };
    const bool MutatorAdded = Scheduler.AddSystem(std::move(Mutator), Error);
    REQUIRE(MutatorAdded);

    REQUIRE(Scheduler.SetSystemEnabled("game.one", false));
    CHECK_FALSE(Scheduler.IsSystemEnabled("game.one"));
    SystemContext Context{};
    REQUIRE(Scheduler.RunStage(SystemStage::Input, Context));
    CHECK(Log == std::vector<std::string>{"engine.one", "game.two"});
    CHECK(AddRejected);
    CHECK(RemoveRejected);
    CHECK_FALSE(Scheduler.IsRunning());

    CHECK(Scheduler.RemoveSystemsWithPrefix("game.") == 2);
    CHECK_FALSE(Scheduler.IsBuilt());
    CHECK(Scheduler.RemoveSystem("engine.mutator"));
    CHECK_FALSE(Scheduler.RemoveSystem("engine.mutator"));
    REQUIRE(Scheduler.Build(Error));
    CHECK(Scheduler.GetStageOrder(SystemStage::Input) == std::vector<std::string>{"engine.one"});

    const plana::core::Json Json = Scheduler.Inspect();
    CHECK(Json["built"].AsBool().value_or(false));
    CHECK(Json["system_count"].AsU64().value_or(0) == 1);
    REQUIRE(Json["stages"]["Input"].Size() == 1);
    CHECK(Json["stages"]["Input"][0]["name"] == "engine.one");
    CHECK(Json["stages"]["Input"][0]["run_count"].AsU64().value_or(0) == 1);
    CHECK(Json["stages"]["Animation"].IsEmpty());
}

TEST_CASE("SystemScheduler systems read and write World components and resources", "[world][ecs][scheduler]") {
    plana::world::World TargetWorld;
    const plana::world::EntityId Mover = TargetWorld.Spawn("Mover");
    TargetWorld.AddOrReplace<plana::world::TransformComponent>(Mover);
    TargetWorld.SetResource(StepClock{});

    SystemScheduler Scheduler;
    std::string Error;
    SystemDescription Clock{};
    Clock.Name = "engine.clock";
    Clock.Stage = SystemStage::PrePhysics;
    Clock.Writes = plana::world::Access<StepClock>();
    Clock.Run = [](SystemContext& Context) {
        auto* ClockState = Context.TargetWorld->TryGetResource<StepClock>();
        REQUIRE(ClockState != nullptr);
        ++ClockState->Ticks;
        ClockState->ElapsedSec += Context.TargetWorld->TryGetResource<plana::world::FixedTime>()->DeltaSec;
    };
    SystemDescription Move{};
    Move.Name = "game.move";
    Move.Stage = SystemStage::PrePhysics;
    Move.After = {"engine.clock"};
    Move.Reads = plana::world::Access<StepClock>();
    Move.Writes = plana::world::Access<plana::world::TransformComponent>();
    Move.Run = [](SystemContext& Context) {
        const auto* ClockState = Context.TargetWorld->TryGetResource<StepClock>();
        Context.TargetWorld->Each<plana::world::TransformComponent>([&](plana::world::EntityId /*Entity*/,
                                                                        plana::world::TransformComponent& Transform) {
            Transform.Position.X = static_cast<plana::f64>(ClockState->Ticks);
        });
    };
    // Registered in reverse dependency order on purpose.
    const bool MoveAdded = Scheduler.AddSystem(std::move(Move), Error);
    const bool ClockAdded = Scheduler.AddSystem(std::move(Clock), Error);
    REQUIRE(MoveAdded);
    REQUIRE(ClockAdded);

    TargetWorld.SetResource(plana::world::FixedTime{.DeltaSec = 0.5});
    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    for (plana::i32 Tick = 0; Tick < 3; ++Tick) {
        REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    }

    CHECK(TargetWorld.TryGet<plana::world::TransformComponent>(Mover)->Position.X == 3.0);
    const StepClock& Stored = *TargetWorld.TryGetResource<StepClock>();
    CHECK(Stored.Ticks == 3);
    CHECK(Stored.ElapsedSec == 1.5);

    // Setting an existing resource assigns in place; resources survive Clear().
    const StepClock* Before = &Stored;
    TargetWorld.SetResource(StepClock{.Ticks = 10, .ElapsedSec = 0.0});
    CHECK(TargetWorld.TryGetResource<StepClock>() == Before);
    CHECK(Before->Ticks == 10);
    TargetWorld.Clear();
    CHECK(TargetWorld.HasResource<StepClock>());
    CHECK(TargetWorld.Inspect().Find("resource_count")->AsU64() == 2u);  // StepClock and FixedTime
    CHECK(TargetWorld.RemoveResource<StepClock>());
    CHECK_FALSE(TargetWorld.HasResource<StepClock>());
    CHECK(TargetWorld.TryGetResource<StepClock>() == nullptr);
}

TEST_CASE("World requests reach the consuming system in send order and Clear drops them", "[world][ecs]") {
    plana::world::World TargetWorld;
    CHECK(TargetWorld.TakeRequests<PlayOnce>().empty());

    SystemScheduler Scheduler;
    std::string Error;
    SystemDescription Sender{};
    Sender.Name = "game.send";
    Sender.Stage = SystemStage::PrePhysics;
    Sender.Run = [](SystemContext& Context) {
        Context.TargetWorld->SendRequest(PlayOnce{.Value = 1});
        Context.TargetWorld->SendRequest(PlayOnce{.Value = 2});
    };
    std::vector<plana::i32> Taken;
    SystemDescription Consumer{};
    Consumer.Name = "engine.consume";
    Consumer.Stage = SystemStage::PrePhysics;
    Consumer.After = {"game.send"};
    Consumer.Run = [&Taken](SystemContext& Context) {
        for (const PlayOnce& Request : Context.TargetWorld->TakeRequests<PlayOnce>()) {
            Taken.push_back(Request.Value);
        }
    };
    const bool ConsumerAdded = Scheduler.AddSystem(std::move(Consumer), Error);
    const bool SenderAdded = Scheduler.AddSystem(std::move(Sender), Error);
    REQUIRE(ConsumerAdded);
    REQUIRE(SenderAdded);

    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    CHECK(Taken == std::vector<plana::i32>{1, 2});
    CHECK(TargetWorld.TakeRequests<PlayOnce>().empty());

    TargetWorld.SendRequest(PlayOnce{.Value = 3});
    TargetWorld.Clear();
    CHECK(TargetWorld.TakeRequests<PlayOnce>().empty());
}

TEST_CASE("World requests are sent by type name and dropped when no system took them for a tick", "[world][ecs]") {
    plana::world::World TargetWorld;
    std::string Error;
    CHECK_FALSE(TargetWorld.SendRequestJson("PlayOnce", {{"value", 1}}, Error));

    TargetWorld.RegisterRequest<PlayOnce>();
    const auto Types = TargetWorld.GetRequestTypes();
    CHECK(std::ranges::any_of(Types, [](const plana::core::TypeDescriptor* Type) {
        return Type->Name == "PlayOnce";
    }));
    REQUIRE(TargetWorld.SendRequestJson("PlayOnce", {{"value", 4}}, Error));
    CHECK_FALSE(TargetWorld.SendRequestJson("PlayOnce", {{"count", 4}}, Error));
    TargetWorld.SendRequest(PlayOnce{.Value = 5});

    // Sent this tick: kept for a consumer that runs before the sender, i.e. on the next tick.
    CHECK(TargetWorld.EndRequestTick().empty());
    TargetWorld.SendRequest(PlayOnce{.Value = 6});
    // Untaken for a whole tick: dropped; the one sent this tick stays.
    const auto Dropped = TargetWorld.EndRequestTick();
    REQUIRE(Dropped.size() == 1);
    CHECK(Dropped[0].TypeName == "PlayOnce");
    CHECK(Dropped[0].Count == 2);
    const std::vector<PlayOnce> Left = TargetWorld.TakeRequests<PlayOnce>();
    REQUIRE(Left.size() == 1);
    CHECK(Left[0].Value == 6);
    CHECK(TargetWorld.EndRequestTick().empty());
}

TEST_CASE(
    "SystemScheduler access check reports components touched without a Reads/Writes entry",
    "[world][ecs][scheduler]"
) {
    using plana::world::CameraComponent;
    using plana::world::PointLightComponent;
    using plana::world::TransformComponent;

    plana::world::World TargetWorld;
    const plana::world::EntityId Lamp = TargetWorld.Spawn("Lamp");
    TargetWorld.AddOrReplace<TransformComponent>(Lamp);
    TargetWorld.AddOrReplace<PointLightComponent>(Lamp);

    SystemScheduler Scheduler;
    std::string Error;

    // Declares only Transform, but also reads PointLight through a query and Camera by name.
    SystemDescription Sloppy{};
    Sloppy.Name = "game.sloppy";
    Sloppy.Stage = SystemStage::PrePhysics;
    Sloppy.Writes = plana::world::Access<plana::world::TransformComponent>();
    Sloppy.Run = [](SystemContext& Context) {
        Context.TargetWorld->Each<TransformComponent, PointLightComponent>(
            [](plana::world::EntityId, TransformComponent& Transform, PointLightComponent&) {
                Transform.Position.X += 1.0;
            }
        );
        (void)Context.TargetWorld->FindPoolByName("Camera");
    };
    // Declares everything it touches, including a component whose pool does not exist yet.
    SystemDescription Tidy{};
    Tidy.Name = "game.tidy";
    Tidy.Stage = SystemStage::PrePhysics;
    Tidy.Reads = plana::world::Access<plana::world::PointLightComponent, plana::world::CameraComponent>();
    Tidy.Run = [](SystemContext& Context) {
        const plana::world::World& ReadOnly = *Context.TargetWorld;
        (void)ReadOnly.TryGet<PointLightComponent>(plana::world::EntityId{});
        (void)ReadOnly.TryGet<CameraComponent>(plana::world::EntityId{});
    };
    const bool SloppyAdded = Scheduler.AddSystem(std::move(Sloppy), Error);
    const bool TidyAdded = Scheduler.AddSystem(std::move(Tidy), Error);
    REQUIRE(SloppyAdded);
    REQUIRE(TidyAdded);

    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;

    // Off by default: nothing is recorded.
    CHECK_FALSE(Scheduler.IsAccessCheckEnabled());
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    CHECK(Scheduler.GetAccessViolations().empty());

    Scheduler.SetAccessCheckEnabled(true);
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    const auto Violations = Scheduler.GetAccessViolations();
    REQUIRE(Violations.size() == 1);
    CHECK(Violations[0].System == "game.sloppy");
    CHECK(Violations[0].Components == std::vector<std::string>{"Camera", "PointLight"});
    // The recorder is detached after each system, so access outside systems is never recorded.
    CHECK(TargetWorld.GetAccessRecorder() == nullptr);

    const plana::core::Json Inspect = Scheduler.Inspect();
    CHECK(Inspect["access_check"] == true);
    CHECK(
        Inspect["stages"]["PrePhysics"][0]["undeclared_access"] ==
        plana::core::Json::MakeArray({"Camera", "PointLight"})
    );
    CHECK(Inspect["stages"]["PrePhysics"][1]["undeclared_access"].IsEmpty());

    Scheduler.ClearAccessViolations();
    CHECK(Scheduler.GetAccessViolations().empty());
}

TEST_CASE(
    "SystemScheduler keeps per-frame stages from changing simulation state",
    "[world][ecs][scheduler][guardrails]"
) {
    using plana::world::CameraComponent;
    using plana::world::PointLightComponent;
    using plana::world::TransformComponent;

    plana::world::World TargetWorld;
    const plana::world::EntityId Lamp = TargetWorld.Spawn("Lamp");
    TargetWorld.AddOrReplace<TransformComponent>(Lamp);

    std::string Error;
    SystemScheduler Scheduler;
    // Reads PointLight but adds it: adding a component is a write.
    SystemDescription ReadOnly{};
    ReadOnly.Name = "game.read_only";
    ReadOnly.Stage = SystemStage::PrePhysics;
    ReadOnly.Reads = plana::world::Access<plana::world::PointLightComponent>();
    ReadOnly.Run = [Lamp](SystemContext& Context) {
        Context.TargetWorld->AddOrReplace<PointLightComponent>(Lamp);
    };
    // Per-frame: declares Camera, yet adds one and spawns an entity.
    SystemDescription FrameSpawner{};
    FrameSpawner.Name = "game.frame_spawner";
    FrameSpawner.Stage = SystemStage::RenderSync;
    FrameSpawner.Writes = plana::world::Access<plana::world::CameraComponent>();
    FrameSpawner.Run = [](SystemContext& Context) {
        const plana::world::EntityId Spawned = Context.TargetWorld->Spawn("Spawned");
        Context.TargetWorld->AddOrReplace<CameraComponent>(Spawned);
    };
    const bool ReadOnlyAdded = Scheduler.AddSystem(std::move(ReadOnly), Error);
    const bool SpawnerAdded = Scheduler.AddSystem(std::move(FrameSpawner), Error);
    REQUIRE(ReadOnlyAdded);
    REQUIRE(SpawnerAdded);
    REQUIRE(Scheduler.Build(Error));
    Scheduler.SetAccessCheckEnabled(true);

    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    REQUIRE(Scheduler.RunStage(SystemStage::RenderSync, Context));

    const auto Violations = Scheduler.GetAccessViolations();
    REQUIRE(Violations.size() == 2);
    CHECK(Violations[0].System == "game.read_only");
    CHECK(Violations[0].Components == std::vector<std::string>{"PointLight (write)"});
    CHECK(Violations[1].System == "game.frame_spawner");
    // Spawn also adds a Name component.
    CHECK(
        Violations[1].Components ==
        std::vector<std::string>{"Camera (write)", "Name", "Name (write)", "entities (create/destroy)"}
    );
}

TEST_CASE("SystemScheduler tie-order seed shuffles only unordered systems", "[world][ecs][scheduler]") {
    SystemScheduler Scheduler;
    std::vector<std::string> Log;
    std::string Error;
    const std::vector<std::string> Free = {"game.a", "game.b", "game.c", "game.d", "game.e", "game.f", "game.g"};
    for (const std::string& Name : Free) {
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem(Name, SystemStage::PrePhysics, Log), Error));
    }
    // game.last must stay after game.a, game.first before game.g, whatever the seed.
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.last", SystemStage::PrePhysics, Log, {"game.a"}), Error));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.first", SystemStage::PrePhysics, Log, {}, {"game.g"}), Error));
    REQUIRE(Scheduler.Build(Error));
    const std::vector<std::string> Registered = Scheduler.GetStageOrder(SystemStage::PrePhysics);
    CHECK_FALSE(Scheduler.GetTieOrderSeed().has_value());

    const auto IndexIn = [](const std::vector<std::string>& Order, const char* Name) {
        return std::ranges::find(Order, Name) - Order.begin();
    };
    bool AnyReordered = false;
    for (plana::u64 Seed = 1; Seed <= 4; ++Seed) {
        Scheduler.SetTieOrderSeed(Seed);
        CHECK_FALSE(Scheduler.IsBuilt());
        REQUIRE(Scheduler.Build(Error));
        const std::vector<std::string> Shuffled = Scheduler.GetStageOrder(SystemStage::PrePhysics);
        CHECK(Shuffled.size() == Registered.size());
        CHECK(IndexIn(Shuffled, "game.a") < IndexIn(Shuffled, "game.last"));
        CHECK(IndexIn(Shuffled, "game.first") < IndexIn(Shuffled, "game.g"));
        AnyReordered = AnyReordered || Shuffled != Registered;

        // The same seed always gives the same order.
        Scheduler.SetTieOrderSeed(std::nullopt);
        Scheduler.SetTieOrderSeed(Seed);
        REQUIRE(Scheduler.Build(Error));
        CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == Shuffled);
    }
    CHECK(AnyReordered);

    Scheduler.SetTieOrderSeed(std::nullopt);
    REQUIRE(Scheduler.Build(Error));
    CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == Registered);
}

TEST_CASE("SystemScheduler tags log lines with the running system and tick", "[world][ecs][scheduler][log]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::core::LogHistory History(16);
    SystemScheduler Scheduler;
    std::string Error;
    SystemDescription Noisy{};
    Noisy.Name = "game.noisy";
    Noisy.Stage = SystemStage::PrePhysics;
    Noisy.Run = [](SystemContext& Context) {
        CHECK(plana::core::GetLogContext().SystemName == "game.noisy");
        CHECK(
            plana::core::GetLogContext().SimTick == Context.TargetWorld->TryGetResource<plana::world::FixedTime>()->Tick
        );
        PLANA_LOG_WARN(Test, "scheduler log context marker");
    };
    const bool NoisyAdded = Scheduler.AddSystem(std::move(Noisy), Error);
    REQUIRE(NoisyAdded);

    plana::world::World TargetWorld;
    TargetWorld.SetResource(plana::world::FixedTime{.Tick = 42});
    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    CHECK(plana::core::GetLogContext().SystemName.empty());
    PLANA_LOG_WARN(Test, "scheduler log outside marker");

    const plana::core::LogHistoryReadResult Read = History.Read(0, plana::core::LogLevel::Warn, 16);
    REQUIRE(Read.Entries.size() == 2u);
    CHECK(Read.Entries[0].Message == "scheduler log context marker");
    CHECK(Read.Entries[0].SystemName == "game.noisy");
    CHECK(Read.Entries[0].SimTick == 42u);
    CHECK(Read.Entries[1].Message == "scheduler log outside marker");
    CHECK(Read.Entries[1].SystemName.empty());
    CHECK(Read.Entries[1].SimTick == 0u);
}

TEST_CASE("SystemScheduler runs message readers after writers", "[world][ecs][scheduler][message]") {
    plana::world::World TargetWorld;
    SystemScheduler Scheduler;
    std::string Error;
    std::vector<plana::usize> SeenCounts;

    SystemDescription Reader{};
    Reader.Name = "game.reader";
    Reader.Stage = SystemStage::PostPhysics;
    Reader.Reads = plana::world::Access<BumpMessage>();
    Reader.Run = [&SeenCounts](SystemContext& Context) {
        SeenCounts.push_back(std::as_const(*Context.TargetWorld).ReadMessages<BumpMessage>().size());
    };
    SystemDescription Writer{};
    Writer.Name = "engine.writer";
    Writer.Stage = SystemStage::PostPhysics;
    Writer.Writes = plana::world::Access<BumpMessage>();
    Writer.Run = [](SystemContext& Context) {
        Context.TargetWorld->WriteMessage(BumpMessage{.Strength = 2});
    };
    // The reader is registered first: the message alone puts the writer ahead of it.
    const bool ReaderAdded = Scheduler.AddSystem(std::move(Reader), Error);
    const bool WriterAdded = Scheduler.AddSystem(std::move(Writer), Error);
    REQUIRE(ReaderAdded);
    REQUIRE(WriterAdded);
    REQUIRE(Scheduler.Build(Error));
    CHECK(
        Scheduler.GetStageOrder(SystemStage::PostPhysics) == std::vector<std::string>{"engine.writer", "game.reader"}
    );

    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    for (plana::i32 Tick = 0; Tick < 2; ++Tick) {
        TargetWorld.ClearMessages();
        REQUIRE(Scheduler.RunStage(SystemStage::PostPhysics, Context));
    }
    // Each tick's reader sees exactly that tick's message.
    CHECK(SeenCounts == std::vector<plana::usize>{1, 1});

    // A reader in an earlier stage than the writer would see nothing: the schedule does not build.
    SystemDescription EarlyReader{};
    EarlyReader.Name = "game.early_reader";
    EarlyReader.Stage = SystemStage::PrePhysics;
    EarlyReader.Reads = plana::world::Access<BumpMessage>();
    EarlyReader.Run = [](SystemContext& /*Context*/) {};
    const bool EarlyReaderAdded = Scheduler.AddSystem(std::move(EarlyReader), Error);
    REQUIRE(EarlyReaderAdded);
    CHECK_FALSE(Scheduler.Build(Error));
    CHECK(Error.find("game.early_reader") != std::string::npos);
    CHECK(Error.find("BumpMessage") != std::string::npos);
}

TEST_CASE("SystemScheduler owns the sync points that apply queued commands", "[world][ecs][scheduler]") {
    plana::world::World World;
    plana::world::SystemScheduler Scheduler;
    std::string Error;
    const plana::world::EntityId Early = World.Spawn("Early");
    const plana::world::EntityId Late = World.Spawn("Late");
    const plana::world::EntityId Framed = World.Spawn("Framed");

    REQUIRE_FALSE(Scheduler.AddSyncPoint("test.render_flush", plana::world::SystemStage::RenderSync, Error));
    CHECK(Error.find("does not change structure") != std::string::npos);
    REQUIRE(Scheduler.AddSyncPoint("test.flush", plana::world::SystemStage::PrePhysics, Error));

    bool EarlyGoneBeforeReader = false;
    bool LateAliveInReader = false;
    plana::world::SystemDescription Queue{
        .Name = "test.queue",
        .Stage = plana::world::SystemStage::PrePhysics,
        .Before = {"test.flush"},
        .Run = [&](plana::world::SystemContext& Context) {
            Context.TargetWorld->GetCommands().Despawn(Early);
        },
    };
    REQUIRE(Scheduler.AddSystem(Queue, Error));
    plana::world::SystemDescription Reader{
        .Name = "test.reader",
        .Stage = plana::world::SystemStage::PrePhysics,
        .After = {"test.flush"},
        .Run = [&](plana::world::SystemContext& Context) {
            EarlyGoneBeforeReader = !Context.TargetWorld->IsAlive(Early);
            Context.TargetWorld->GetCommands().Despawn(Late);
            LateAliveInReader = Context.TargetWorld->IsAlive(Late);
        },
    };
    REQUIRE(Scheduler.AddSystem(Reader, Error));

    plana::world::SystemContext Context{.TargetWorld = &World};
    REQUIRE(Scheduler.RunStage(plana::world::SystemStage::PrePhysics, Context));
    // The named sync point applies what ran before it; the stage's end applies the rest.
    CHECK(EarlyGoneBeforeReader);
    CHECK(LateAliveInReader);
    CHECK_FALSE(World.IsAlive(Late));

    World.GetCommands().Despawn(Framed);
    Scheduler.RunFrameStartSyncPoint(World);
    CHECK_FALSE(World.IsAlive(Framed));

    const plana::core::Json Inspected = Scheduler.Inspect();
    std::vector<std::string> SyncPoints;
    const plana::core::Json& Points = Inspected["sync_points"];
    for (plana::usize Index = 0; Index < Points.Size(); ++Index) {
        const std::string* Point = Points[Index].AsString();
        SyncPoints.emplace_back(Point != nullptr ? *Point : "");
    }
    CHECK(
        SyncPoints ==
        std::vector<std::string>{
            "frame_start",
            "Input.end",
            "test.flush",
            "PrePhysics.end",
            "Physics.end",
            "TransformSync.end",
            "PostPhysics.end",
            "Animation.end",
        }
    );
    CHECK(Inspected["stages"]["PrePhysics"][1]["sync_point"].AsBool().value_or(false));
}

TEST_CASE("SystemScheduler runs request senders before the one taker", "[world][ecs][scheduler]") {
    const plana::test::ScopedConsoleSilence Silence;
    plana::world::World World;
    World.RegisterRequest<PlayOnce>();
    std::vector<std::string> Log;
    std::string Error;
    SystemScheduler Scheduler;

    // Registered taker first: without the request edge it would run before the sender.
    SystemDescription Taker = MakeLoggingSystem("engine.take", SystemStage::PrePhysics, Log);
    Taker.Takes = plana::world::Access<PlayOnce>();
    std::vector<plana::i32> Taken;
    Taker.Run = [&](SystemContext& Context) {
        Log.emplace_back("engine.take");
        for (const PlayOnce& Request : Context.TargetWorld->TakeRequests<PlayOnce>()) {
            Taken.push_back(Request.Value);
        }
    };
    SystemDescription Sender = MakeLoggingSystem("game.send", SystemStage::PrePhysics, Log);
    Sender.Sends = plana::world::Access<PlayOnce>();
    Sender.Run = [&](SystemContext& Context) {
        Log.emplace_back("game.send");
        Context.TargetWorld->SendRequest(PlayOnce{.Value = 1});
    };
    // A sender in a later stage: its request waits for the next tick.
    SystemDescription LateSender = MakeLoggingSystem("game.late_send", SystemStage::PostPhysics, Log);
    LateSender.Sends = plana::world::Access<PlayOnce>();
    LateSender.Run = [&](SystemContext& Context) {
        Context.TargetWorld->SendRequest(PlayOnce{.Value = 2});
    };
    REQUIRE(Scheduler.AddSystem(Taker, Error));
    REQUIRE(Scheduler.AddSystem(Sender, Error));
    REQUIRE(Scheduler.AddSystem(LateSender, Error));
    REQUIRE(Scheduler.Build(Error));
    CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == std::vector<std::string>{"game.send", "engine.take"});

    SystemContext Context{.TargetWorld = &World};
    for (plana::i32 Tick = 0; Tick < 2; ++Tick) {
        REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
        REQUIRE(Scheduler.RunStage(SystemStage::PostPhysics, Context));
        CHECK(World.EndRequestTick().empty());
    }
    CHECK(Taken == std::vector<plana::i32>{1, 2, 1});

    SystemDescription SecondTaker = MakeLoggingSystem("engine.take_too", SystemStage::Physics, Log);
    SecondTaker.Takes = plana::world::Access<PlayOnce>();
    REQUIRE(Scheduler.AddSystem(SecondTaker, Error));
    CHECK_FALSE(Scheduler.Build(Error));
    CHECK(Error.find("taken by both 'engine.take' and 'engine.take_too'") != std::string::npos);
}

// A second World kind's scheduler is the same class over its own stage enum (plana::ui does this for its stages).
template class plana::world::BasicSystemScheduler<scheduler_test::PanelStage>;

TEST_CASE("SystemScheduler runs another World kind's stages by their own rules", "[world][ecs][scheduler]") {
    using PanelScheduler = plana::world::BasicSystemScheduler<PanelStage>;
    STATIC_REQUIRE(plana::world::StageCount<PanelStage> == 2);
    STATIC_REQUIRE(plana::world::IsFixedTickStage(SystemStage::Animation));
    STATIC_REQUIRE_FALSE(plana::world::IsFixedTickStage(SystemStage::RenderSync));
    STATIC_REQUIRE_FALSE(plana::world::IsFixedTickStage(PanelStage::Layout));

    plana::world::World Panels;
    const plana::world::EntityId Panel = Panels.Spawn("Panel");
    Panels.AddOrReplace<plana::world::TransformComponent>(Panel);

    PanelScheduler Scheduler;
    Scheduler.SetAccessCheckEnabled(true);
    std::string Error;
    REQUIRE(Scheduler.AddSystem(
        plana::world::MakeSystem<PanelStage>({.Name = "panel.count", .Stage = PanelStage::Layout}, &CountPanels),
        Error
    ));
    // A per-frame stage of this World changes structure: it may spawn, and its end applies queued commands.
    REQUIRE(Scheduler.AddSyncPoint("panel.flush", PanelStage::Draw, Error));
    PanelScheduler::DescriptionType Spawner{
        .Name = "panel.spawn",
        .Stage = PanelStage::Draw,
        .Before = {"panel.flush"},
        .Run = [Panel](PanelScheduler::ContextType& Context) {
            Context.TargetWorld->GetCommands().Despawn(Panel);
            (void)Context.TargetWorld->Spawn("Popup");
        },
    };
    const bool AddedSpawner = Scheduler.AddSystem(std::move(Spawner), Error);
    REQUIRE(AddedSpawner);

    PanelRuns = 0;
    PanelScheduler::ContextType Context{.TargetWorld = &Panels};
    REQUIRE(Scheduler.RunStage(PanelStage::Layout, Context));
    REQUIRE(Scheduler.RunStage(PanelStage::Draw, Context));
    CHECK(PanelRuns == 1);
    CHECK_FALSE(Panels.IsAlive(Panel));
    CHECK(Scheduler.GetStageOrder(PanelStage::Draw) == std::vector<std::string>{"panel.spawn", "panel.flush"});

    // Spawn adds a Name component, which panel.spawn did not declare; nothing is reported for the structure change.
    const auto Violations = Scheduler.GetAccessViolations();
    REQUIRE(Violations.size() == 1);
    CHECK(Violations[0].Components == std::vector<std::string>{"Name", "Name (write)"});

    const plana::core::Json Inspected = Scheduler.Inspect();
    CHECK(Inspected["stages"].Contains("Layout"));
    CHECK(Inspected["stages"]["Draw"].Size() == 2);
}
