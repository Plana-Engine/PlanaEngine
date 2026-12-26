#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Types.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemSchedulerImpl.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

struct BumpMessage {
    using IsMessage = std::true_type;

    plana::i32 Strength = 0;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Description =
            plana::core::TypeBuilder<BumpMessage>("Test message").Field("Strength", &BumpMessage::Strength).Build();
        return Description;
    }
};

struct StepClock {
    static constexpr bool IsEngineResource = true;
    plana::u64 Ticks = 0;
    plana::f64 ElapsedSec = 0.0;
};

}  // namespace

// In a named namespace: explicitly instantiating the scheduler over a stage enum with internal linkage leaves its
// unused members as unused internal functions (GCC -Wunused-function).
namespace scheduler_test {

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

struct PlayOnceRequest {
    plana::i32 Value = 0;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Description = plana::core::TypeBuilder<PlayOnceRequest>("Test request")
                                                                   .Field("Value", &PlayOnceRequest::Value)
                                                                   .Describe("Payload")
                                                                   .Build();
        return Description;
    }
};

}  // namespace

TEST_CASE("SystemScheduler orders systems by After/Before with registration-order ties", "[world][ecs][scheduler]") {
    SystemScheduler Scheduler;
    std::vector<std::string> Log;

    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.c", SystemStage::PrePhysics, Log, {"game.a"})));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.b", SystemStage::PrePhysics, Log)));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.a", SystemStage::PrePhysics, Log)));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.d", SystemStage::PrePhysics, Log, {}, {"game.b"})));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("engine.input", SystemStage::Input, Log, {}, {"game.c"})));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("engine.anim", SystemStage::Animation, Log, {"game.d"})));

    REQUIRE(Scheduler.Build());
    CHECK(Scheduler.IsBuilt());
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

TEST_CASE("SystemScheduler stops a tick system in a pause unless it says it runs on", "[world][ecs][scheduler]") {
    using namespace plana;
    using world::WhilePaused;
    world::World World;
    world::SystemScheduler Systems;
    std::vector<std::string> Ran;
    const auto Add = [&](const char* Name, world::SystemStage Stage, WhilePaused InPause) {
        REQUIRE(Systems.AddSystem({
            .Name = Name,
            .Stage = Stage,
            .InPause = InPause,
            .Run = [&Ran, Name](world::SystemContext&) {
                Ran.emplace_back(Name);
            },
        }));
    };
    Add("play", world::SystemStage::Gameplay, WhilePaused::Stops);
    Add("menu", world::SystemStage::Gameplay, WhilePaused::RunsInGamePause);
    Add("sync", world::SystemStage::Gameplay, WhilePaused::RunsInAnyPause);
    Add("draw", world::SystemStage::Extract, WhilePaused::Stops);
    const auto RunWith = [&](const world::FixedTime& Time) {
        World.SetResource(Time);
        Ran.clear();
        world::SystemContext Context{.TargetWorld = &World};
        REQUIRE(Systems.RunStage(world::SystemStage::Gameplay, Context));
        REQUIRE(Systems.RunStage(world::SystemStage::Extract, Context));
        return Ran;
    };

    CHECK(RunWith({}) == std::vector<std::string>{"play", "menu", "sync", "draw"});
    CHECK(
        RunWith({.DeltaSec = 0.0f, .Pause = world::TimePause::ByGame}) ==
        std::vector<std::string>{"menu", "sync", "draw"}
    );
    CHECK(RunWith({.DeltaSec = 0.0f, .Pause = world::TimePause::ByTools}) == std::vector<std::string>{"sync", "draw"});
}

TEST_CASE("SystemScheduler rejects invalid registrations and unbuildable schedules", "[world][ecs][scheduler]") {
    std::vector<std::string> Log;
    std::string Error;

    SECTION("duplicate, empty name and missing Run are rejected at AddSystem") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.one", SystemStage::Input, Log)));
        Error =
            plana::test::FailureMessage(Scheduler.AddSystem(MakeLoggingSystem("a.one", SystemStage::Animation, Log)));
        CHECK(Error.find("already registered") != std::string::npos);
        CHECK_FALSE(Scheduler.AddSystem(MakeLoggingSystem("", SystemStage::Input, Log)));
        SystemDescription NoRun{};
        NoRun.Name = "a.no_run";
        CHECK_FALSE(Scheduler.AddSystem(NoRun));
        SystemDescription FrameSystemWithPause = MakeLoggingSystem("a.draw", SystemStage::Extract, Log);
        FrameSystemWithPause.InPause = plana::world::WhilePaused::RunsInAnyPause;
        CHECK(plana::test::FailureMessage(Scheduler.AddSystem(FrameSystemWithPause)).contains("leave InPause out"));
        CHECK(Scheduler.GetSystemCount() == 1);
    }

    SECTION("AddSystems stops at the first refused system and returns its error") {
        SystemScheduler Scheduler;
        const plana::core::Result<void> Added = Scheduler.AddSystems({
            MakeLoggingSystem("a.one", SystemStage::Input, Log),
            MakeLoggingSystem("a.one", SystemStage::Input, Log),
            MakeLoggingSystem("", SystemStage::Input, Log),
            MakeLoggingSystem("a.two", SystemStage::Input, Log),
        });
        REQUIRE_FALSE(Added);
        CHECK(Added.error().Code == plana::core::ErrorCode::Refused);
        CHECK(Added.error().Message == "system 'a.one' is already registered");
        CHECK(Scheduler.GetSystemCount() == 1);
    }

    SECTION("unknown references fail the build and RunStage runs nothing") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.one", SystemStage::Input, Log, {"a.typo"})));
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.find("a.typo") != std::string::npos);
        SystemContext Context{};
        const plana::core::Result<void> Ran = Scheduler.RunStage(SystemStage::Input, Context);
        REQUIRE_FALSE(Ran);
        CHECK(Ran.error().Message.find("the system schedule does not build") != std::string::npos);
        CHECK(Ran.error().Message.find("a.typo") != std::string::npos);
        CHECK(Log.empty());
        CHECK(Scheduler.Inspect().StringOr("build_error").find("a.typo") != std::string::npos);
    }

    SECTION("cross-stage contradictions fail the build") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.early", SystemStage::Input, Log, {"a.late"})));
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.late", SystemStage::Animation, Log)));
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.find("later stage") != std::string::npos);
    }

    SECTION("cycles fail the build and name the systems involved") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.x", SystemStage::Physics, Log, {"a.y"})));
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.y", SystemStage::Physics, Log, {"a.x"})));
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.free", SystemStage::Physics, Log)));
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.find("cycle") != std::string::npos);
        CHECK(Error.find("'a.y' -> 'a.x' (After in a.x) -> 'a.y' (After in a.y)") != std::string::npos);
        CHECK(Error.find("a.free") == std::string::npos);
    }

    SECTION("self references fail the build") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.self", SystemStage::Input, Log, {}, {"a.self"})));
        CHECK_FALSE(Scheduler.Build());
    }
}

TEST_CASE("SystemScheduler enable, removal and structural edits during a run", "[world][ecs][scheduler]") {
    SystemScheduler Scheduler;
    std::vector<std::string> Log;

    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("engine.one", SystemStage::Input, Log)));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.one", SystemStage::Input, Log)));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.two", SystemStage::Input, Log)));

    bool AddRejected = false;
    bool RemoveRejected = false;
    SystemDescription Mutator{};
    Mutator.Name = "engine.mutator";
    Mutator.Stage = SystemStage::Input;
    Mutator.Run = [&](SystemContext& /*Context*/) {
        AddRejected = !Scheduler.AddSystem(MakeLoggingSystem("late.add", SystemStage::Input, Log));
        RemoveRejected = !Scheduler.RemoveSystem("engine.one");
        CHECK(Scheduler.IsRunning());
        SystemContext Nested{};
        const plana::core::Result<void> NestedRun = Scheduler.RunStage(SystemStage::Animation, Nested);
        CHECK((!NestedRun && NestedRun.error().Code == plana::core::ErrorCode::Refused));
    };
    const bool MutatorAdded = Scheduler.AddSystem(std::move(Mutator)).has_value();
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
    REQUIRE(Scheduler.Build());
    CHECK(Scheduler.GetStageOrder(SystemStage::Input) == std::vector<std::string>{"engine.one"});

    const plana::core::Json Json = Scheduler.Inspect();
    CHECK(Json["built"] == true);
    CHECK(Json["system_count"] == 1);
    REQUIRE(Json["stages"]["Input"].Size() == 1);
    CHECK(Json["stages"]["Input"][0]["name"] == "engine.one");
    CHECK(Json["stages"]["Input"][0]["run_count"] == 1);
    CHECK(Json["stages"]["Animation"].IsEmpty());
}

TEST_CASE("SystemScheduler systems read and write World components and resources", "[world][ecs][scheduler]") {
    plana::world::World TargetWorld;
    const plana::world::EntityId Mover = TargetWorld.Spawn("Mover");
    TargetWorld.AddOrReplace<plana::world::TransformComponent>(Mover);
    TargetWorld.SetResource(StepClock{});

    SystemScheduler Scheduler;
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
        Context.TargetWorld->Each<plana::world::TransformComponent>([&](plana::world::EntityId Entity,
                                                                        plana::world::TransformComponent Transform) {
            Transform.Position.X = static_cast<plana::f64>(ClockState->Ticks);
            Context.TargetWorld->Set(Entity, Transform);
        });
    };
    const bool MoveAdded = Scheduler.AddSystem(std::move(Move)).has_value();
    const bool ClockAdded = Scheduler.AddSystem(std::move(Clock)).has_value();
    REQUIRE(MoveAdded);
    REQUIRE(ClockAdded);

    TargetWorld.SetResource(plana::world::FixedTime{.DeltaSec = 0.5});
    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    for (plana::i32 Tick = 0; Tick < 3; ++Tick) {
        REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    }

    CHECK(TargetWorld.Get<plana::world::TransformComponent>(Mover).Position.X == 3.0);
    const StepClock& Stored = *TargetWorld.TryGetResource<StepClock>();
    CHECK(Stored.Ticks == 3);
    CHECK(Stored.ElapsedSec == 1.5);

    const StepClock* Before = &Stored;
    TargetWorld.SetResource(StepClock{.Ticks = 10, .ElapsedSec = 0.0});
    CHECK(TargetWorld.TryGetResource<StepClock>() == Before);
    CHECK(Before->Ticks == 10);
    TargetWorld.Clear();
    CHECK(TargetWorld.HasResource<StepClock>());
    CHECK(TargetWorld.Inspect().Find("resource_count")->AsU64() == 3u);  // TransformSyncCache, StepClock and FixedTime
    TargetWorld.RemoveResource<StepClock>();
    CHECK_FALSE(TargetWorld.HasResource<StepClock>());
    CHECK(TargetWorld.TryGetResource<StepClock>() == nullptr);
}

TEST_CASE("World requests reach the consuming system in send order and Clear drops them", "[world][ecs]") {
    plana::world::World TargetWorld;
    CHECK(TargetWorld.TakeRequests<PlayOnceRequest>().empty());

    SystemScheduler Scheduler;
    SystemDescription Sender{};
    Sender.Name = "game.send";
    Sender.Stage = SystemStage::PrePhysics;
    Sender.Run = [](SystemContext& Context) {
        Context.TargetWorld->SendRequest(PlayOnceRequest{.Value = 1});
        Context.TargetWorld->SendRequest(PlayOnceRequest{.Value = 2});
    };
    std::vector<plana::i32> Taken;
    SystemDescription Consumer{};
    Consumer.Name = "engine.consume";
    Consumer.Stage = SystemStage::PrePhysics;
    Consumer.After = {"game.send"};
    Consumer.Run = [&Taken](SystemContext& Context) {
        for (const PlayOnceRequest& Request : Context.TargetWorld->TakeRequests<PlayOnceRequest>()) {
            Taken.push_back(Request.Value);
        }
    };
    const bool ConsumerAdded = Scheduler.AddSystem(std::move(Consumer)).has_value();
    const bool SenderAdded = Scheduler.AddSystem(std::move(Sender)).has_value();
    REQUIRE(ConsumerAdded);
    REQUIRE(SenderAdded);

    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    CHECK(Taken == std::vector<plana::i32>{1, 2});
    CHECK(TargetWorld.TakeRequests<PlayOnceRequest>().empty());

    TargetWorld.SendRequest(PlayOnceRequest{.Value = 3});
    TargetWorld.Clear();
    CHECK(TargetWorld.TakeRequests<PlayOnceRequest>().empty());
}

TEST_CASE("World requests are sent by type name and dropped when no system took them for a tick", "[world][ecs]") {
    plana::world::World TargetWorld;
    const plana::core::Result<void> Unknown = TargetWorld.SendRequestJson("PlayOnceRequest", {{"value", 1}});
    REQUIRE_FALSE(Unknown);
    CHECK(Unknown.error().Code == plana::core::ErrorCode::NotFound);

    TargetWorld.RegisterRequest<PlayOnceRequest>();
    const auto Types = TargetWorld.GetRequestTypes();
    CHECK(std::ranges::any_of(Types, [](const plana::core::TypeDescriptor* Type) {
        return Type->Name == "PlayOnceRequest";
    }));
    REQUIRE(TargetWorld.SendRequestJson("PlayOnceRequest", {{"value", 4}}));
    const plana::core::Result<void> BadField = TargetWorld.SendRequestJson("PlayOnceRequest", {{"count", 4}});
    REQUIRE_FALSE(BadField);
    CHECK(BadField.error().Code == plana::core::ErrorCode::InvalidData);
    TargetWorld.SendRequest(PlayOnceRequest{.Value = 5});

    CHECK(TargetWorld.EndRequestTick().empty());
    TargetWorld.SendRequest(PlayOnceRequest{.Value = 6});
    const auto Dropped = TargetWorld.EndRequestTick();
    REQUIRE(Dropped.size() == 1);
    CHECK(Dropped[0].TypeName == "PlayOnceRequest");
    CHECK(Dropped[0].Count == 2);
    const std::vector<PlayOnceRequest> Left = TargetWorld.TakeRequests<PlayOnceRequest>();
    REQUIRE(Left.size() == 1);
    CHECK(Left[0].Value == 6);
    CHECK(TargetWorld.EndRequestTick().empty());
}

TEST_CASE("World messages are read by type name", "[world][ecs]") {
    plana::world::World TargetWorld;
    CHECK_FALSE(TargetWorld.ReadMessagesJson("BumpMessage"));

    TargetWorld.RegisterMessage<BumpMessage>();
    const auto Types = TargetWorld.GetMessageTypes();
    REQUIRE(Types.size() == 1);
    CHECK(Types[0]->Name == "BumpMessage");
    CHECK(std::ranges::none_of(TargetWorld.GetRequestTypes(), [](const plana::core::TypeDescriptor* Type) {
        return Type->Name == "BumpMessage";
    }));

    TargetWorld.WriteMessage(BumpMessage{.Strength = 2});
    const plana::core::Result<plana::core::Json> ThisTick = TargetWorld.ReadMessagesJson("BumpMessage");
    REQUIRE(ThisTick);
    REQUIRE(ThisTick->Size() == 1);
    CHECK((*ThisTick)[plana::usize{0}]["strength"].AsI64() == 2);

    TargetWorld.ClearMessages();
    CHECK(TargetWorld.ReadMessages<BumpMessage>().empty());
}
TEST_CASE("SystemScheduler tie-order seed shuffles only unordered systems", "[world][ecs][scheduler]") {
    SystemScheduler Scheduler;
    std::vector<std::string> Log;
    const std::vector<std::string> Free = {"game.a", "game.b", "game.c", "game.d", "game.e", "game.f", "game.g"};
    for (const std::string& Name : Free) {
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem(Name, SystemStage::PrePhysics, Log)));
    }
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.last", SystemStage::PrePhysics, Log, {"game.a"})));
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("game.first", SystemStage::PrePhysics, Log, {}, {"game.g"})));
    REQUIRE(Scheduler.Build());
    const std::vector<std::string> Registered = Scheduler.GetStageOrder(SystemStage::PrePhysics);
    CHECK_FALSE(Scheduler.TryGetTieOrderSeed().has_value());

    const auto IndexIn = [](const std::vector<std::string>& Order, const char* Name) {
        return std::ranges::find(Order, Name) - Order.begin();
    };
    bool AnyReordered = false;
    for (plana::u64 Seed = 1; Seed <= 4; ++Seed) {
        Scheduler.SetTieOrderSeed(Seed);
        CHECK_FALSE(Scheduler.IsBuilt());
        REQUIRE(Scheduler.Build());
        const std::vector<std::string> Shuffled = Scheduler.GetStageOrder(SystemStage::PrePhysics);
        CHECK(Shuffled.size() == Registered.size());
        CHECK(IndexIn(Shuffled, "game.a") < IndexIn(Shuffled, "game.last"));
        CHECK(IndexIn(Shuffled, "game.first") < IndexIn(Shuffled, "game.g"));
        AnyReordered = AnyReordered || Shuffled != Registered;

        Scheduler.SetTieOrderSeed(std::nullopt);
        Scheduler.SetTieOrderSeed(Seed);
        REQUIRE(Scheduler.Build());
        CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == Shuffled);
    }
    CHECK(AnyReordered);

    Scheduler.SetTieOrderSeed(std::nullopt);
    REQUIRE(Scheduler.Build());
    CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == Registered);
}

TEST_CASE("SystemScheduler tags log lines with the running system and tick", "[world][ecs][scheduler][log]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::core::LogHistory History(16);
    SystemScheduler Scheduler;
    SystemDescription Noisy{};
    Noisy.Name = "game.noisy";
    Noisy.Stage = SystemStage::PrePhysics;
    Noisy.Run = [](SystemContext& Context) {
        CHECK(plana::core::GetLogContext().SystemName == "game.noisy");
        CHECK(
            plana::core::GetLogContext().SimTick == Context.TargetWorld->TryGetResource<plana::world::FixedTime>()->Tick
        );
        PLANA_LOG_WARN("scheduler log context marker");
    };
    const bool NoisyAdded = Scheduler.AddSystem(std::move(Noisy)).has_value();
    REQUIRE(NoisyAdded);

    plana::world::World TargetWorld;
    TargetWorld.SetResource(plana::world::FixedTime{.Tick = 42});
    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    CHECK(plana::core::GetLogContext().SystemName.empty());
    PLANA_LOG_WARN("scheduler log outside marker");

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
    TargetWorld.RegisterMessage<BumpMessage>();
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
    const bool ReaderAdded = Scheduler.AddSystem(std::move(Reader)).has_value();
    const bool WriterAdded = Scheduler.AddSystem(std::move(Writer)).has_value();
    REQUIRE(ReaderAdded);
    REQUIRE(WriterAdded);
    REQUIRE(Scheduler.Build());
    CHECK(
        Scheduler.GetStageOrder(SystemStage::PostPhysics) == std::vector<std::string>{"engine.writer", "game.reader"}
    );

    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    for (plana::i32 Tick = 0; Tick < 2; ++Tick) {
        TargetWorld.ClearMessages();
        REQUIRE(Scheduler.RunStage(SystemStage::PostPhysics, Context));
    }
    CHECK(SeenCounts == std::vector<plana::usize>{1, 1});

    SystemDescription EarlyReader{};
    EarlyReader.Name = "game.early_reader";
    EarlyReader.Stage = SystemStage::PrePhysics;
    EarlyReader.Reads = plana::world::Access<BumpMessage>();
    EarlyReader.Run = [](SystemContext& /*Context*/) {};
    const bool EarlyReaderAdded = Scheduler.AddSystem(std::move(EarlyReader)).has_value();
    REQUIRE(EarlyReaderAdded);
    Error = plana::test::FailureMessage(Scheduler.Build());
    CHECK(Error.find("game.early_reader") != std::string::npos);
    CHECK(Error.find("BumpMessage") != std::string::npos);
}

TEST_CASE("SystemScheduler orders systems by the data they share", "[world][ecs][scheduler]") {
    const plana::test::ScopedConsoleSilence Silence;
    SystemScheduler Scheduler;
    std::vector<std::string> Log;
    const auto Add = [&](const std::string& Name,
                         SystemStage Stage,
                         plana::world::SystemAccess Reads,
                         plana::world::SystemAccess Writes,
                         std::vector<std::string> After = {},
                         std::vector<std::string> Before = {}) {
        SystemDescription Description = MakeLoggingSystem(Name, Stage, Log, std::move(After), std::move(Before));
        Description.Reads = std::move(Reads);
        Description.Writes = std::move(Writes);
        const bool Added = Scheduler.AddSystem(std::move(Description)).has_value();
        REQUIRE(Added);
    };
    const plana::world::SystemAccess Clock = plana::world::Access<StepClock>();
    const plana::world::SystemAccess Bump = plana::world::Access<BumpMessage>();
    const plana::world::SystemAccess Other = plana::world::Access<plana::world::TransformComponent>();
    const plana::world::SystemAccess Third = plana::world::Access<plana::world::CameraComponent>();
    std::string Error;

    SECTION("a reader runs after the writer, whichever was added first") {
        Add("game.look", SystemStage::PrePhysics, Clock, {});
        Add("game.move", SystemStage::PrePhysics, {}, Clock);
        REQUIRE(Scheduler.Build());
        CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == std::vector<std::string>{"game.move", "game.look"});
        const plana::core::Json RunsAfter = Scheduler.Inspect()["stages"]["PrePhysics"][1]["runs_after"];
        REQUIRE(RunsAfter.Size() == 1u);
        CHECK(RunsAfter[0]["system"] == "game.move");
        CHECK(RunsAfter[0]["because"] == "reads StepClock");
    }

    SECTION("a reader with Before reads the value of the last tick") {
        Add("game.move", SystemStage::PrePhysics, {}, Clock);
        Add("game.look", SystemStage::PrePhysics, Clock, {}, {}, {"game.move"});
        REQUIRE(Scheduler.Build());
        CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == std::vector<std::string>{"game.look", "game.move"});
    }

    SECTION("each reads what the other writes") {
        Add("game.move", SystemStage::PrePhysics, Bump, Clock);
        Add("game.look", SystemStage::PrePhysics, Clock, Other);
        Add("game.turn", SystemStage::PrePhysics, Other, Clock);
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.find("'game.look' and 'game.turn'") != std::string::npos);
        CHECK(Error.find("each reads what the other writes") != std::string::npos);
    }

    SECTION("a circle of readers and writers") {
        Add("game.a", SystemStage::PrePhysics, Clock, Other);
        Add("game.b", SystemStage::PrePhysics, Other, Third);
        Add("game.c", SystemStage::PrePhysics, Third, Clock);
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.find("ordering cycle in stage PrePhysics") != std::string::npos);
        CHECK(Error.find("(reads StepClock)") != std::string::npos);
        CHECK(Error.find("add Before") != std::string::npos);
    }

    SECTION("two writers, also of one message") {
        Add("game.move", SystemStage::PrePhysics, {}, Clock);
        Add("game.push", SystemStage::PrePhysics, {}, Clock);
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(
            Error ==
            "systems 'game.move' and 'game.push' (PrePhysics) have no order, but both write StepClock: add After or "
            "Before to one of them"
        );
        CHECK_FALSE(Scheduler.IsBuilt());
        Add("game.hit", SystemStage::PostPhysics, {}, Bump);
        Add("game.fall", SystemStage::PostPhysics, {}, Bump);
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.find("'game.move' and 'game.push'") != std::string::npos);
        CHECK(Error.find("'game.hit' and 'game.fall'") != std::string::npos);
    }

    SECTION("an order through a system between them is an order") {
        Add("game.move", SystemStage::PrePhysics, {}, Clock);
        Add("game.between", SystemStage::PrePhysics, {}, {}, {"game.move"});
        Add("game.push", SystemStage::PrePhysics, {}, Clock, {"game.between"});
        CHECK(Scheduler.Build());
    }

    SECTION("a message writer and its reader are ordered already") {
        Add("game.listen", SystemStage::PostPhysics, Bump, {});
        Add("game.hit", SystemStage::PostPhysics, {}, Bump);
        CHECK(Scheduler.Build());
    }

    SECTION("systems that never run in the same tick need no order") {
        const auto AddInCase = [&](const std::string& Name, std::string_view Case) {
            SystemDescription Description = MakeLoggingSystem(Name, SystemStage::PrePhysics, Log);
            Description.Writes = Clock;
            Description.OnlyIn = {
                .Switch = plana::core::StringId::FromText("door"),
                .Case = plana::core::StringId::FromText(Case),
            };
            const bool Added = Scheduler.AddSystem(std::move(Description)).has_value();
            REQUIRE(Added);
        };
        AddInCase("game.open", "open");
        AddInCase("game.shut", "shut");
        CHECK(Scheduler.Build());
        AddInCase("game.shut_too", "shut");
        Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.find("'game.shut' and 'game.shut_too'") != std::string::npos);
        CHECK(Error.find("game.open") == std::string::npos);
    }

    SECTION("readers, and systems of two stages, need no order") {
        Add("game.look", SystemStage::PrePhysics, Clock, {});
        Add("game.listen", SystemStage::PrePhysics, Clock, {});
        Add("game.move", SystemStage::PostPhysics, {}, Clock);
        CHECK(Scheduler.Build());
    }
}

TEST_CASE("SystemScheduler owns the sync points that apply queued commands", "[world][ecs][scheduler]") {
    plana::world::World World;
    plana::world::SystemScheduler Scheduler;
    std::string Error;
    const plana::world::EntityId Early = World.Spawn("Early");
    const plana::world::EntityId Late = World.Spawn("Late");
    const plana::world::EntityId Framed = World.Spawn("Framed");

    Error = plana::test::FailureMessage(
        Scheduler.AddSyncPoint("test.render_flush", plana::world::SystemStage::FrameUpdate)
    );
    CHECK(Error.find("does not change structure") != std::string::npos);
    REQUIRE(Scheduler.AddSyncPoint("test.flush", plana::world::SystemStage::PrePhysics));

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
    REQUIRE(Scheduler.AddSystem(Queue));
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
    REQUIRE(Scheduler.AddSystem(Reader));

    plana::world::SystemContext Context{.TargetWorld = &World};
    REQUIRE(Scheduler.RunStage(plana::world::SystemStage::PrePhysics, Context));
    CHECK(EarlyGoneBeforeReader);
    CHECK(LateAliveInReader);
    CHECK_FALSE(World.IsAlive(Late));

    World.GetCommands().Despawn(Framed);
    World.ApplyCommands();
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
            "PostPhysics.end",
            "Gameplay.end",
            "Animation.end",
            "StateTransition.end",
        }
    );
    CHECK(Inspected["stages"]["PrePhysics"][1]["sync_point"] == true);
}

TEST_CASE("SystemScheduler runs request senders before the one taker", "[world][ecs][scheduler]") {
    const plana::test::ScopedConsoleSilence Silence;
    plana::world::World World;
    World.RegisterRequest<PlayOnceRequest>();
    std::vector<std::string> Log;
    std::string Error;
    SystemScheduler Scheduler;

    SystemDescription Taker = MakeLoggingSystem("engine.take", SystemStage::PrePhysics, Log);
    Taker.Takes = plana::world::Access<PlayOnceRequest>();
    std::vector<plana::i32> Taken;
    Taker.Run = [&](SystemContext& Context) {
        Log.emplace_back("engine.take");
        for (const PlayOnceRequest& Request : Context.TargetWorld->TakeRequests<PlayOnceRequest>()) {
            Taken.push_back(Request.Value);
        }
    };
    SystemDescription Sender = MakeLoggingSystem("game.send", SystemStage::PrePhysics, Log);
    Sender.Sends = plana::world::Access<PlayOnceRequest>();
    Sender.Run = [&](SystemContext& Context) {
        Log.emplace_back("game.send");
        Context.TargetWorld->SendRequest(PlayOnceRequest{.Value = 1});
    };
    SystemDescription LateSender = MakeLoggingSystem("game.late_send", SystemStage::PostPhysics, Log);
    LateSender.Sends = plana::world::Access<PlayOnceRequest>();
    LateSender.Run = [&](SystemContext& Context) {
        Context.TargetWorld->SendRequest(PlayOnceRequest{.Value = 2});
    };
    REQUIRE(Scheduler.AddSystem(Taker));
    REQUIRE(Scheduler.AddSystem(Sender));
    REQUIRE(Scheduler.AddSystem(LateSender));
    REQUIRE(Scheduler.Build());
    CHECK(Scheduler.GetStageOrder(SystemStage::PrePhysics) == std::vector<std::string>{"game.send", "engine.take"});

    SystemContext Context{.TargetWorld = &World};
    for (plana::i32 Tick = 0; Tick < 2; ++Tick) {
        REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
        REQUIRE(Scheduler.RunStage(SystemStage::PostPhysics, Context));
        CHECK(World.EndRequestTick().empty());
    }
    CHECK(Taken == std::vector<plana::i32>{1, 2, 1});

    SystemDescription SecondTaker = MakeLoggingSystem("engine.take_too", SystemStage::Physics, Log);
    SecondTaker.Takes = plana::world::Access<PlayOnceRequest>();
    REQUIRE(Scheduler.AddSystem(SecondTaker));
    Error = plana::test::FailureMessage(Scheduler.Build());
    CHECK(Error.find("taken by both 'engine.take' and 'engine.take_too'") != std::string::npos);
}

template class plana::world::BasicSystemScheduler<scheduler_test::PanelStage>;

TEST_CASE("SystemScheduler runs another World kind's stages by their own rules", "[world][ecs][scheduler]") {
    using PanelScheduler = plana::world::BasicSystemScheduler<PanelStage>;
    STATIC_REQUIRE(plana::world::StageCount<PanelStage> == 2);
    STATIC_REQUIRE(plana::world::IsFixedTickStage(SystemStage::Animation));
    STATIC_REQUIRE_FALSE(plana::world::IsFixedTickStage(SystemStage::FrameUpdate));
    STATIC_REQUIRE_FALSE(plana::world::IsFixedTickStage(PanelStage::Layout));

    plana::world::World Panels;
    const plana::world::EntityId Panel = Panels.Spawn("Panel");
    Panels.AddOrReplace<plana::world::TransformComponent>(Panel);

    PanelScheduler Scheduler;
    REQUIRE(Scheduler.AddSystem(
        plana::world::MakeSystem<PanelStage>({.Name = "panel.count", .Stage = PanelStage::Layout}, &CountPanels)
    ));
    REQUIRE(Scheduler.AddSyncPoint("panel.flush", PanelStage::Draw));
    PanelScheduler::DescriptionType Spawner{
        .Name = "panel.spawn",
        .Stage = PanelStage::Draw,
        .Before = {"panel.flush"},
        .Run = [Panel](PanelScheduler::ContextType& Context) {
            Context.TargetWorld->GetCommands().Despawn(Panel);
            CHECK(Context.TargetWorld->Spawn("Popup").IsValid());
        },
    };
    const bool AddedSpawner = Scheduler.AddSystem(std::move(Spawner)).has_value();
    REQUIRE(AddedSpawner);

    PanelRuns = 0;
    PanelScheduler::ContextType Context{.TargetWorld = &Panels};
    REQUIRE(Scheduler.RunStage(PanelStage::Layout, Context));
    REQUIRE(Scheduler.RunStage(PanelStage::Draw, Context));
    CHECK(PanelRuns == 1);
    CHECK_FALSE(Panels.IsAlive(Panel));
    CHECK(Scheduler.GetStageOrder(PanelStage::Draw) == std::vector<std::string>{"panel.spawn", "panel.flush"});

    const plana::core::Json Inspected = Scheduler.Inspect();
    CHECK(Inspected["stages"].Contains("Layout"));
    CHECK(Inspected["stages"]["Draw"].Size() == 2);
}

TEST_CASE("SystemScheduler orders a system that writes only its own kind of entity by itself", "[world][scheduler]") {
    const plana::test::ScopedConsoleSilence Silence;
    using plana::world::Access;
    using plana::world::ScopeOrder;
    using plana::world::TransformComponent;
    SystemScheduler Scheduler;
    std::vector<std::string> Log;
    const auto Add = [&](const std::string& Name,
                         plana::world::SystemAccess Reads,
                         plana::world::WriteScope Scope = {},
                         std::vector<std::string> After = {}) {
        SystemDescription Description = MakeLoggingSystem(Name, SystemStage::Gameplay, Log, std::move(After));
        Description.Reads = std::move(Reads);
        Description.Writes = Access<TransformComponent>();
        Description.WritesOnly = std::move(Scope);
        const plana::core::Result<void> Added = Scheduler.AddSystem(std::move(Description));
        REQUIRE(Added);
    };
    const plana::world::SystemAccess Cameras = Access<plana::world::CameraComponent>();
    const auto Order = [&Scheduler] {
        return Scheduler.GetStageOrder(SystemStage::Gameplay);
    };

    SECTION("it runs after the others unless it says before") {
        Add("engine.camera", Cameras, {.OnlyWith = Cameras});
        Add("game.move", {});
        REQUIRE(Scheduler.Build());
        CHECK(Order() == std::vector<std::string>{"game.move", "engine.camera"});
        const plana::core::Json RunsAfter = Scheduler.Inspect()["stages"]["Gameplay"][1]["runs_after"];
        REQUIRE(RunsAfter.Size() == 1u);
        CHECK(RunsAfter[0]["because"] == "'engine.camera' writes Transform only with Camera");
    }

    SECTION("before the others") {
        Add("game.move", {});
        Add("engine.camera", Cameras, {.OnlyWith = Cameras, .Order = ScopeOrder::BeforeOthers});
        REQUIRE(Scheduler.Build());
        CHECK(Order() == std::vector<std::string>{"engine.camera", "game.move"});
    }

    SECTION("an order a system gives itself wins") {
        Add("engine.camera", Cameras, {.OnlyWith = Cameras});
        Add("game.move", {}, {}, {"engine.camera"});
        REQUIRE(Scheduler.Build());
        CHECK(Order() == std::vector<std::string>{"engine.camera", "game.move"});
    }

    SECTION("a system that names the same kind of entity still needs an order") {
        Add("engine.camera", Cameras, {.OnlyWith = Cameras});
        Add("game.shake", Cameras);
        const std::string Error = plana::test::FailureMessage(Scheduler.Build());
        CHECK(Error.contains("'engine.camera' and 'game.shake'"));
        CHECK(Error.contains("both write Transform"));
    }
}
