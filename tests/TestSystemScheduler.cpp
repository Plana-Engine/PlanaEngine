#include <catch2/catch_test_macros.hpp>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

namespace {

using plana::world::SystemContext;
using plana::world::SystemDesc;
using plana::world::SystemScheduler;
using plana::world::SystemStage;

SystemDesc MakeLoggingSystem(
    const std::string& Name,
    SystemStage Stage,
    std::vector<std::string>& Log,
    std::vector<std::string> After = {},
    std::vector<std::string> Before = {}
) {
    SystemDesc Desc{};
    Desc.Name = Name;
    Desc.Stage = Stage;
    Desc.After = std::move(After);
    Desc.Before = std::move(Before);
    Desc.Run = [&Log, Name](SystemContext& /*Context*/) {
        Log.push_back(Name);
    };
    return Desc;
}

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
    REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("engine.anim", SystemStage::Anim, Log, {"game.d"}), Error));

    REQUIRE(Scheduler.Build(Error));
    CHECK(Scheduler.IsBuilt());
    // Ties go to the earliest registered ready system: a (c waits on a), then c, then d (b waits on d), then b.
    CHECK(
        Scheduler.GetStageOrder(SystemStage::PrePhysics) ==
        std::vector<std::string>{"game.a", "game.c", "game.d", "game.b"}
    );

    SystemContext Context{};
    for (const SystemStage Stage : {SystemStage::Input, SystemStage::PrePhysics, SystemStage::Anim}) {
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
        CHECK_FALSE(Scheduler.AddSystem(MakeLoggingSystem("a.one", SystemStage::Anim, Log), Error));
        CHECK(Error.find("already registered") != std::string::npos);
        CHECK_FALSE(Scheduler.AddSystem(MakeLoggingSystem("", SystemStage::Input, Log), Error));
        SystemDesc NoRun{};
        NoRun.Name = "a.no_run";
        CHECK_FALSE(Scheduler.AddSystem(NoRun, Error));
        SystemDesc BadStage = MakeLoggingSystem("a.bad_stage", SystemStage::Count, Log);
        CHECK_FALSE(Scheduler.AddSystem(BadStage, Error));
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
        CHECK(Scheduler.Inspect()["build_error"].get<std::string>().find("a.typo") != std::string::npos);
    }

    SECTION("cross-stage contradictions fail the build") {
        SystemScheduler Scheduler;
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.early", SystemStage::Input, Log, {"a.late"}), Error));
        REQUIRE(Scheduler.AddSystem(MakeLoggingSystem("a.late", SystemStage::Anim, Log), Error));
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
    SystemDesc Mutator{};
    Mutator.Name = "engine.mutator";
    Mutator.Stage = SystemStage::Input;
    Mutator.Run = [&](SystemContext& /*Context*/) {
        std::string InnerError;
        AddRejected = !Scheduler.AddSystem(MakeLoggingSystem("late.add", SystemStage::Input, Log), InnerError);
        RemoveRejected = !Scheduler.RemoveSystem("engine.one");
        CHECK(Scheduler.IsRunning());
        SystemContext Nested{};
        CHECK_FALSE(Scheduler.RunStage(SystemStage::Anim, Nested));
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

    const nlohmann::json Json = Scheduler.Inspect();
    CHECK(Json["built"].get<bool>());
    CHECK(Json["system_count"].get<plana::usize>() == 1);
    REQUIRE(Json["stages"]["Input"].size() == 1);
    CHECK(Json["stages"]["Input"][0]["name"] == "engine.one");
    CHECK(Json["stages"]["Input"][0]["run_count"].get<plana::u64>() == 1);
    CHECK(Json["stages"]["Anim"].empty());
}

TEST_CASE("SystemScheduler systems read and write World components and resources", "[world][ecs][scheduler]") {
    struct StepClock {
        plana::u64 Ticks = 0;
        plana::f64 ElapsedSeconds = 0.0;
    };

    plana::world::World TargetWorld;
    const plana::world::EntityId Mover = TargetWorld.CreateEntity("Mover");
    TargetWorld.AddOrReplace<plana::world::TransformComponent>(Mover);
    TargetWorld.SetResource(StepClock{});

    SystemScheduler Scheduler;
    std::string Error;
    SystemDesc Clock{};
    Clock.Name = "engine.clock";
    Clock.Stage = SystemStage::PrePhysics;
    Clock.Writes = {"StepClock"};
    Clock.Run = [](SystemContext& Context) {
        auto* ClockState = Context.TargetWorld->TryGetResource<StepClock>();
        REQUIRE(ClockState != nullptr);
        ++ClockState->Ticks;
        ClockState->ElapsedSeconds += Context.DeltaSeconds;
    };
    SystemDesc Move{};
    Move.Name = "game.move";
    Move.Stage = SystemStage::PrePhysics;
    Move.After = {"engine.clock"};
    Move.Reads = {"StepClock"};
    Move.Writes = {"TransformComponent"};
    Move.Run = [](SystemContext& Context) {
        const auto* ClockState = Context.TargetWorld->TryGetResource<StepClock>();
        Context.TargetWorld->EachDeterministic<plana::world::TransformComponent>(
            [&](plana::world::EntityId /*Entity*/, plana::world::TransformComponent& Transform) {
                Transform.Position.X = static_cast<plana::f64>(ClockState->Ticks);
            }
        );
    };
    // Registered in reverse dependency order on purpose.
    const bool MoveAdded = Scheduler.AddSystem(std::move(Move), Error);
    const bool ClockAdded = Scheduler.AddSystem(std::move(Clock), Error);
    REQUIRE(MoveAdded);
    REQUIRE(ClockAdded);

    SystemContext Context{};
    Context.TargetWorld = &TargetWorld;
    Context.DeltaSeconds = 0.5;
    for (int Tick = 0; Tick < 3; ++Tick) {
        REQUIRE(Scheduler.RunStage(SystemStage::PrePhysics, Context));
    }

    CHECK(TargetWorld.TryGet<plana::world::TransformComponent>(Mover)->Position.X == 3.0);
    const StepClock& Stored = *TargetWorld.TryGetResource<StepClock>();
    CHECK(Stored.Ticks == 3);
    CHECK(Stored.ElapsedSeconds == 1.5);

    // Setting an existing resource assigns in place; resources survive Clear().
    const StepClock* Before = &Stored;
    TargetWorld.SetResource(StepClock{.Ticks = 10, .ElapsedSeconds = 0.0});
    CHECK(TargetWorld.TryGetResource<StepClock>() == Before);
    CHECK(Before->Ticks == 10);
    TargetWorld.Clear();
    CHECK(TargetWorld.HasResource<StepClock>());
    CHECK(TargetWorld.Inspect()["resource_count"].get<plana::usize>() == 1);
    CHECK(TargetWorld.RemoveResource<StepClock>());
    CHECK_FALSE(TargetWorld.HasResource<StepClock>());
    CHECK(TargetWorld.TryGetResource<StepClock>() == nullptr);
}

TEST_CASE(
    "SystemScheduler access check reports components touched without a Reads/Writes entry",
    "[world][ecs][scheduler]"
) {
    using plana::world::CameraComponent;
    using plana::world::PointLightComponent;
    using plana::world::TransformComponent;

    plana::world::World TargetWorld;
    const plana::world::EntityId Lamp = TargetWorld.CreateEntity("Lamp");
    TargetWorld.AddOrReplace<TransformComponent>(Lamp);
    TargetWorld.AddOrReplace<PointLightComponent>(Lamp);

    SystemScheduler Scheduler;
    std::string Error;

    // Declares only Transform, but also reads PointLight through a query and Camera by name.
    SystemDesc Sloppy{};
    Sloppy.Name = "game.sloppy";
    Sloppy.Stage = SystemStage::PrePhysics;
    Sloppy.Writes = {"Transform"};
    Sloppy.Run = [](SystemContext& Context) {
        Context.TargetWorld->EachDeterministic<TransformComponent, PointLightComponent>(
            [](plana::world::EntityId, TransformComponent& Transform, PointLightComponent&) {
                Transform.Position.X += 1.0;
            }
        );
        (void)Context.TargetWorld->FindPoolByName("Camera");
    };
    // Declares everything it touches, including a component whose pool does not exist yet.
    SystemDesc Tidy{};
    Tidy.Name = "game.tidy";
    Tidy.Stage = SystemStage::PrePhysics;
    Tidy.Reads = {"PointLight", "Camera"};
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

    const nlohmann::json Inspect = Scheduler.Inspect();
    CHECK(Inspect["access_check"] == true);
    CHECK(Inspect["stages"]["PrePhysics"][0]["undeclared_access"] == nlohmann::json::array({"Camera", "PointLight"}));
    CHECK(Inspect["stages"]["PrePhysics"][1]["undeclared_access"].empty());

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
    const plana::world::EntityId Lamp = TargetWorld.CreateEntity("Lamp");
    TargetWorld.AddOrReplace<TransformComponent>(Lamp);

    std::string Error;
    {
        // Build refuses a per-frame system that writes what a fixed-tick system reads.
        SystemScheduler Scheduler;
        SystemDesc Tick{};
        Tick.Name = "game.follow";
        Tick.Stage = SystemStage::PrePhysics;
        Tick.Reads = {"Transform"};
        Tick.Run = [](SystemContext&) {};
        SystemDesc Frame{};
        Frame.Name = "game.smooth";
        Frame.Stage = SystemStage::RenderSync;
        Frame.Writes = {"Transform"};
        Frame.Run = [](SystemContext&) {};
        const bool TickAdded = Scheduler.AddSystem(std::move(Tick), Error);
        const bool FrameAdded = Scheduler.AddSystem(std::move(Frame), Error);
        REQUIRE(TickAdded);
        REQUIRE(FrameAdded);
        CHECK_FALSE(Scheduler.Build(Error));
        CHECK(Error.find("game.smooth") != std::string::npos);
        CHECK(Error.find("game.follow") != std::string::npos);
    }

    SystemScheduler Scheduler;
    // Reads PointLight but adds it: adding a component is a write.
    SystemDesc ReadOnly{};
    ReadOnly.Name = "game.read_only";
    ReadOnly.Stage = SystemStage::PrePhysics;
    ReadOnly.Reads = {"PointLight"};
    ReadOnly.Run = [Lamp](SystemContext& Context) {
        Context.TargetWorld->AddOrReplace<PointLightComponent>(Lamp);
    };
    // Per-frame: declares Camera, yet adds one and spawns an entity.
    SystemDesc FrameSpawner{};
    FrameSpawner.Name = "game.frame_spawner";
    FrameSpawner.Stage = SystemStage::RenderSync;
    FrameSpawner.Writes = {"Camera"};
    FrameSpawner.Run = [](SystemContext& Context) {
        const plana::world::EntityId Spawned = Context.TargetWorld->CreateEntity("Spawned");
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
    // CreateEntity also adds a Name component.
    CHECK(
        Violations[1].Components ==
        std::vector<std::string>{"Camera (write)", "Name", "Name (write)", "entities (create/destroy)"}
    );
}
