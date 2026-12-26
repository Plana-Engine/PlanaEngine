#include <algorithm>
#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <concepts>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestLogLevels.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/cli/CliApp.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

TEST_CASE("Platform Headless synthetic InputFrame injection and key transitions", "[runtime][platform][input]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::platform::Platform PlatformLayer;
    plana::platform::PlatformConfig Config{};
    Config.Mode = plana::platform::PlatformMode::Headless;
    REQUIRE(PlatformLayer.Initialize(Config));

    plana::platform::InputFrame Frame0{};
    Frame0.SetKeyDown(plana::platform::KeyCode::Space, true);
    Frame0.SetKeyDown(plana::platform::KeyCode::KeyW, true);
    PlatformLayer.InjectInput(Frame0);

    plana::platform::InputFrame Frame1{};
    Frame1.SetKeyDown(plana::platform::KeyCode::Space, true);
    PlatformLayer.InjectInput(Frame1);

    plana::platform::InputFrame Frame2{};
    Frame2.SetKeyDown(plana::platform::KeyCode::Space, false);
    PlatformLayer.InjectInput(Frame2);

    const auto Out0 = PlatformLayer.PollEvents(0, 1.0f / 60.0f);
    REQUIRE(Out0.IsKeyDown(plana::platform::KeyCode::Space));
    REQUIRE(Out0.WasKeyPressed(plana::platform::KeyCode::Space));
    REQUIRE(!Out0.WasKeyReleased(plana::platform::KeyCode::Space));

    const auto Out1 = PlatformLayer.PollEvents(1, 1.0f / 60.0f);
    REQUIRE(Out1.IsKeyDown(plana::platform::KeyCode::Space));
    REQUIRE(!Out1.WasKeyPressed(plana::platform::KeyCode::Space));
    REQUIRE(Out1.WasKeyReleased(plana::platform::KeyCode::KeyW));

    const auto Out2 = PlatformLayer.PollEvents(2, 1.0f / 60.0f);
    REQUIRE(!Out2.IsKeyDown(plana::platform::KeyCode::Space));
    REQUIRE(Out2.WasKeyReleased(plana::platform::KeyCode::Space));

    PlatformLayer.Shutdown();
}

TEST_CASE("A key pressed and released between two polls still shows its press", "[runtime][platform][input]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    platform::InputFrame Tap{};
    Tap.RecordKeyEvent(platform::KeyCode::Space, true);
    Tap.RecordKeyEvent(platform::KeyCode::Space, false);
    Tap.AddKeyDownChanges({});
    CHECK(Tap.WasKeyPressed(platform::KeyCode::Space));
    CHECK(Tap.WasKeyReleased(platform::KeyCode::Space));
    CHECK_FALSE(Tap.IsKeyDown(platform::KeyCode::Space));

    platform::Platform PlatformLayer;
    platform::PlatformConfig PlatformSettings{};
    PlatformSettings.Mode = platform::PlatformMode::Headless;
    REQUIRE(PlatformLayer.Initialize(PlatformSettings));
    PlatformLayer.InjectInput(Tap);
    PlatformLayer.InjectInput(platform::InputFrame{});
    const platform::InputFrame Polled = PlatformLayer.PollEvents(0, 1.0f / 60.0f);
    CHECK(Polled.WasKeyPressed(platform::KeyCode::Space));
    CHECK(Polled.WasKeyReleased(platform::KeyCode::Space));
    CHECK_FALSE(Polled.IsKeyDown(platform::KeyCode::Space));
    const platform::InputFrame Next = PlatformLayer.PollEvents(1, 1.0f / 60.0f);
    CHECK_FALSE(Next.WasKeyPressed(platform::KeyCode::Space));
    CHECK_FALSE(Next.WasKeyReleased(platform::KeyCode::Space));
    PlatformLayer.Shutdown();

    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 1;
    runtime::Runtime EngineRuntime;
    REQUIRE(EngineRuntime.Initialize(Config));
    EngineRuntime.ClearWorldScene("quick_tap_test");
    REQUIRE(
        EngineRuntime.PatchTuning("input_bindings", {{"contexts", {{"Default", {{"actions", {{"jump", {"Space"}}}}}}}}})
    );
    EngineRuntime.GetPlatform().InjectInput(Tap);
    REQUIRE(EngineRuntime.StepFrame());
    const core::Json Input = test::ValueOf(EngineRuntime.InspectSubsystem("input"));
    CHECK(Input["actions_pressed"] == core::Json::MakeArray({"jump"}));
    CHECK(Input["actions_down"] == core::Json::MakeArray());
    EngineRuntime.Shutdown();
}

TEST_CASE("engine_state \"systems\" is the full schedule", "[runtime][inspect]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.WorkerThreads = 1;
    runtime::Runtime EngineRuntime;
    REQUIRE(EngineRuntime.Initialize(Config));
    CHECK(
        std::ranges::find(runtime::Runtime::GetSubsystemNames(), "systems") !=
        runtime::Runtime::GetSubsystemNames().end()
    );
    const core::Json Systems = test::ValueOf(EngineRuntime.InspectSubsystem("systems"));
    const core::Json Full = EngineRuntime.Inspect();
    CHECK(Systems == Full["systems"]);
    EngineRuntime.Shutdown();
}

TEST_CASE("Platform Headless has no window to show full screen", "[runtime][platform]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::platform::Platform PlatformLayer;
    plana::platform::PlatformConfig Config{};
    Config.Mode = plana::platform::PlatformMode::Headless;
    REQUIRE(PlatformLayer.Initialize(Config));

    PlatformLayer.SetFullScreenKeyEnabled(false);
    PlatformLayer.SetWindowFullScreen(true);
    REQUIRE_FALSE(PlatformLayer.IsWindowFullScreen());
    PlatformLayer.SetFullScreenKeyEnabled(true);

    PlatformLayer.Shutdown();
}

TEST_CASE("Free camera ascends/descends with RMB + E/Q only", "[runtime][input]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 1;

    runtime::Runtime EngineRuntime;
    REQUIRE(EngineRuntime.Initialize(Config));
    EngineRuntime.ClearWorldScene("free_camera_test");

    world::World& RuntimeWorld = EngineRuntime.GetWorld();
    const world::EntityId Camera = RuntimeWorld.Spawn("FreeCamera");
    RuntimeWorld.AddOrReplace<world::TransformComponent>(Camera);
    RuntimeWorld.AddOrReplace<world::CameraComponent>(Camera);
    RuntimeWorld.AddOrReplace<world::FreeFlyCameraComponent>(Camera);

    const auto StepWithKeys = [&](bool RightMouse, std::initializer_list<platform::KeyCode> Keys) {
        const f64 Before = RuntimeWorld.Get<world::TransformComponent>(Camera).Position.Y;
        platform::InputFrame Frame{};
        Frame.SetKeyDown(platform::KeyCode::MouseRight, RightMouse);
        for (const platform::KeyCode Key : Keys) {
            Frame.SetKeyDown(Key, true);
        }
        EngineRuntime.GetPlatform().InjectInput(Frame);
        REQUIRE(EngineRuntime.StepFrame());
        return RuntimeWorld.Get<world::TransformComponent>(Camera).Position.Y - Before;
    };

    CHECK(StepWithKeys(true, {platform::KeyCode::KeyE}) > 1e-4);
    CHECK(StepWithKeys(false, {platform::KeyCode::KeyE}) == Catch::Approx(0.0));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ}) < -1e-4);
    CHECK(StepWithKeys(false, {platform::KeyCode::KeyQ}) == Catch::Approx(0.0));

    for (const platform::KeyCode Key :
         {platform::KeyCode::Numpad9,
          platform::KeyCode::PageUp,
          platform::KeyCode::Numpad7,
          platform::KeyCode::PageDown}) {
        INFO("Unbound key: " << plana::core::EnumName(Key));
        CHECK(StepWithKeys(true, {Key}) == Catch::Approx(0.0));
    }

    CHECK(StepWithKeys(true, {platform::KeyCode::Space, platform::KeyCode::LeftControl}) == Catch::Approx(0.0));

    CHECK(plana::core::EnumFromName<platform::KeyCode>("Numpad7") == platform::KeyCode::Numpad7);
    CHECK_FALSE(plana::core::EnumFromName<platform::KeyCode>("Count").has_value());

    plana::core::Json Contexts =
        EngineRuntime.GetWorld().TuningToJson("input_bindings", plana::core::FieldFilter::Saved)["contexts"];
    Contexts["FreeCamera"]["actions"]["fly_up"] = plana::test::ParseJsonText(R"(["KeyR"])");
    const plana::core::Json FlyUpPatch{{"contexts", std::move(Contexts)}};
    REQUIRE(EngineRuntime.PatchTuning("input_bindings", FlyUpPatch));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyR}) > 1e-4);
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyE}) == Catch::Approx(0.0));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ}) < -1e-4);

    RuntimeWorld.Remove<world::FreeFlyCameraComponent>(Camera);
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ, platform::KeyCode::KeyW}) == Catch::Approx(0.0));

    EngineRuntime.Shutdown();
}

TEST_CASE("Runtime executes explicit 8-stage pipeline deterministically in Headless mode", "[runtime]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    using plana::world::SystemStage;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 2;
    Config.MaxFrames = 10;
    Config.DeterministicClock = true;

    REQUIRE(EngineRuntime.Initialize(Config));

    std::vector<std::string> Recorded;
    std::atomic<plana::u64> ParallelPhysicsWork{0};

    const std::array<SystemStage, 10> AllStages = {
        SystemStage::Input,
        SystemStage::PrePhysics,
        SystemStage::Physics,
        SystemStage::PostPhysics,
        SystemStage::Gameplay,
        SystemStage::Animation,
        SystemStage::StateTransition,
        SystemStage::FrameUpdate,
        SystemStage::Extract,
        SystemStage::Render,
    };

    const plana::u64 BeforeTicks = EngineRuntime.RegisterFrameHook(
        plana::runtime::FrameHookPoint::BeforeTicks,
        [&Recorded](const plana::runtime::FrameContext&) {
            Recorded.emplace_back("BeforeTicks");
        }
    );
    std::vector<std::unique_ptr<plana::test::ScopedTestSystem>> StageSystems;
    for (const SystemStage Stage : plana::world::StagesOf<SystemStage>) {
        if (!plana::world::IsFixedTickStage(Stage)) {
            continue;
        }
        StageSystems.push_back(
            std::make_unique<plana::test::ScopedTestSystem>(
                EngineRuntime,
                plana::world::SystemDescription{
                    .Name = std::format("test.record_{}", plana::core::EnumName(Stage)),
                    .Stage = Stage,
                    .Run = [Stage, &Recorded, &ParallelPhysicsWork, &EngineRuntime](plana::world::SystemContext&) {
                        Recorded.emplace_back(plana::core::EnumName(Stage));
                        if (Stage == SystemStage::Physics) {
                            plana::core::JobPool& Jobs = EngineRuntime.GetJobPool();
                            Jobs.ParallelFor(64, 16, [&](plana::u32) {
                                ParallelPhysicsWork.fetch_add(1, std::memory_order_relaxed);
                            });
                        }
                    },
                }
            )
        );
    }
    const plana::u64 BeforeRender = EngineRuntime.RegisterFrameHook(
        plana::runtime::FrameHookPoint::BeforeRender,
        [&Recorded](const plana::runtime::FrameContext&) {
            Recorded.emplace_back("BeforeRender");
        }
    );

    const plana::runtime::RuntimeStats Stats = plana::test::ValueOf(EngineRuntime.Run());
    REQUIRE(Stats.FramesExecuted == 10);
    REQUIRE(EngineRuntime.GetSimTick() == 10);
    REQUIRE(ParallelPhysicsWork.load() == 640);
    const std::vector<std::string> FrameOrder = {
        "BeforeTicks",
        "Input",
        "PrePhysics",
        "Physics",
        "PostPhysics",
        "Gameplay",
        "Animation",
        "StateTransition",
        "BeforeRender",
    };
    REQUIRE(Recorded.size() == 10 * FrameOrder.size());
    for (plana::usize FrameIndex = 0; FrameIndex < 10; ++FrameIndex) {
        for (plana::usize Index = 0; Index < FrameOrder.size(); ++Index) {
            REQUIRE(Recorded[FrameIndex * FrameOrder.size() + Index] == FrameOrder[Index]);
        }
    }
    EngineRuntime.UnregisterFrameHook(BeforeTicks);
    EngineRuntime.UnregisterFrameHook(BeforeRender);

    const plana::core::Json Snapshot = EngineRuntime.Inspect();
    REQUIRE(Snapshot["mode"] == "Headless");
    REQUIRE(Snapshot["stats"]["frames_executed"] == 10);
    REQUIRE(Snapshot["stats"]["sim_ticks_executed"] == 10);

    const plana::core::Json Performance = EngineRuntime.CapturePerformanceSnapshot();
    const plana::core::Json& StageMs = Performance["cpu_stages_ms"];
    REQUIRE(StageMs.IsObject());
    REQUIRE(StageMs.Size() == AllStages.size());
    for (SystemStage Stage : AllStages) {
        const std::string StageName(plana::core::EnumName(Stage));
        REQUIRE(StageMs.Contains(StageName));
        const plana::core::Json& Entry = StageMs[StageName];
        REQUIRE(plana::test::ValueOf(Entry["avg_ms"].AsF64()) >= 0.0);
        REQUIRE(plana::test::ValueOf(Entry["max_ms"].AsF64()) >= plana::test::ValueOf(Entry["last_ms"].AsF64()));
    }
    REQUIRE(plana::test::ValueOf(StageMs["Physics"]["max_ms"].AsF64()) > 0.0);

    EngineRuntime.Shutdown();
}

TEST_CASE("Runtime::Run gives back why a frame failed", "[runtime]") {
    const plana::test::ScopedConsoleSilence Quiet;
    plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-failed-frame");
    Config.MaxFrames = 10;
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    {
        const plana::test::ScopedTestSystem NeverRuns(
            Engine,
            plana::world::SystemDescription{
                .Name = "test.after_itself",
                .Stage = plana::world::SystemStage::Physics,
                .After = {"test.after_itself"},
                .Run = [](plana::world::SystemContext&) {},
            }
        );
        const plana::core::Result<plana::runtime::RuntimeStats> Stats = Engine.Run();
        REQUIRE_FALSE(Stats);
        INFO(Stats.error().Message);
        CHECK(Stats.error().Message.contains("test.after_itself"));
    }
    Engine.Shutdown();
}

namespace {

using ProbeNothingWorld = plana::gameplay::GameWorld<plana::world::Reads<>, plana::world::Writes<>>;

class LifecycleProbeModule final : public plana::gameplay::IGameModule {
public:
    explicit LifecycleProbeModule(bool InRegisterSucceeds)
        : RegisterSucceeds(InRegisterSucceeds) {}

    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "lifecycle_probe";
    }

    void OnRegisterSystems(plana::gameplay::GameSystemRegistrar& Systems) override {
        ++RegisterCalls;
        if (!RegisterSucceeds) {
            Systems.Add<ProbeNothingWorld>(
                {.Name = "physics.extra", .Stage = plana::world::SystemStage::Input},
                [](ProbeNothingWorld& /*World*/) {}
            );
        }
    }

    plana::i32 RegisterCalls = 0;

private:
    bool RegisterSucceeds = true;
};

}  // namespace

TEST_CASE("Runtime::Initialize failure unwinds every started subsystem and stays re-initializable", "[runtime]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;

    SECTION("a game module whose systems fail to register leaves no engine subsystem running") {
        LifecycleProbeModule Rejecting(false);
        REQUIRE_FALSE(EngineRuntime.Initialize(Config, &Rejecting));
        CHECK_FALSE(EngineRuntime.IsInitialized());
        CHECK_FALSE(EngineRuntime.GetPhysicsWorld().IsInitialized());
        CHECK(Rejecting.RegisterCalls == 1);

        LifecycleProbeModule Accepting(true);
        REQUIRE(EngineRuntime.Initialize(Config, &Accepting));
        CHECK(EngineRuntime.GetPhysicsWorld().IsInitialized());
        CHECK(EngineRuntime.StepFrame());
        EngineRuntime.Shutdown();
        CHECK(Accepting.RegisterCalls == 1);
    }

#if defined(PLANA_HEADLESS_ONLY)
    SECTION("a failure after the game's systems registered shuts physics down") {
        LifecycleProbeModule Accepting(true);
        Config.Mode = plana::runtime::RuntimeMode::Window;
        REQUIRE_FALSE(EngineRuntime.Initialize(Config, &Accepting));
        CHECK_FALSE(EngineRuntime.IsInitialized());
        CHECK_FALSE(EngineRuntime.GetPhysicsWorld().IsInitialized());
        CHECK(Accepting.RegisterCalls == 1);
    }
#endif
}

TEST_CASE("Runtime::Initialize says why it did not start", "[runtime]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;

    SECTION("a tick rate out of range") {
        Config.Project.FixedTickHz = 0u;
        CHECK(plana::test::FailureMessage(EngineRuntime.Initialize(Config)).find("fixed tick rate 0 Hz") == 0u);
    }
    SECTION("a game module that refuses its systems") {
        LifecycleProbeModule Rejecting(false);
        CHECK(
            plana::test::FailureMessage(EngineRuntime.Initialize(Config, &Rejecting)) ==
            "game module 'lifecycle_probe' did not register its systems: game system 'physics.extra' must be "
            "named 'lifecycle_probe.<system>'"
        );
    }
    SECTION("an initial scene that does not load") {
        Config.InitialScenePath = "engine://scenes/no_such_scene.scene.json";
        CHECK(
            plana::test::FailureMessage(EngineRuntime.Initialize(Config))
                .starts_with("initial scene 'engine://scenes/no_such_scene.scene.json': ")
        );
        CHECK_FALSE(EngineRuntime.IsInitialized());
    }
#if defined(PLANA_HEADLESS_ONLY)
    SECTION("window mode in a headless build") {
        Config.Mode = plana::runtime::RuntimeMode::Window;
        CHECK(
            plana::test::FailureMessage(EngineRuntime.Initialize(Config)) ==
            "platform: window mode needs a build with PLANA_HEADLESS_ONLY=OFF"
        );
    }
#endif
}

TEST_CASE("Runtime::Initialize puts every tuning domain back to its code defaults", "[runtime][tuning]") {
    const std::filesystem::path EmptyContent = plana::test::MakeUniqueTemporaryPath("plana_tuning_reset_content");
    std::filesystem::create_directories(EmptyContent);

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = EmptyContent.generic_string();
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    const auto InspectAllWithoutRevisions = [&EngineRuntime]() {
        plana::core::Json Values = plana::core::Json::MakeObject();
        for (const plana::world::TuningSlot& Slot : EngineRuntime.GetWorld().GetTunings()) {
            plana::core::Json Domain = plana::world::InspectTuning(EngineRuntime.GetWorld(), Slot.Name);
            Domain.Erase("revision");
            Values[std::string(Slot.Name)] = std::move(Domain);
        }
        return Values;
    };
    const plana::core::Json Defaults = InspectAllWithoutRevisions();

    REQUIRE(EngineRuntime.PatchTuning("surface_materials", {{"ice_friction", 0.07}}));
    REQUIRE(EngineRuntime.PatchTuning("spring_bone", {{"reference_rate_hz", 40.0}}));
    REQUIRE(InspectAllWithoutRevisions() != Defaults);

    EngineRuntime.Shutdown();
    REQUIRE(EngineRuntime.Initialize(Config));
    CHECK(InspectAllWithoutRevisions() == Defaults);
    EngineRuntime.Shutdown();

    std::error_code RemoveError;
    std::filesystem::remove_all(EmptyContent, RemoveError);
}

namespace {

struct StageOrderProbeResource {
    static constexpr auto OnSceneLoad = plana::world::SceneLoad::Reset;
    std::vector<std::string> Ran;
    bool AllDeltasPositive = true;
    bool SawResolvedInput = false;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor =
            plana::core::TypeBuilder<StageOrderProbeResource>(
                "Test game resource: what the stage order probe systems saw."
            )
                .Field("Ran", &StageOrderProbeResource::Ran)
                .Field("AllDeltasPositive", &StageOrderProbeResource::AllDeltasPositive)
                .Field("SawResolvedInput", &StageOrderProbeResource::SawResolvedInput)
                .Build();
        return Descriptor;
    }
};

using ProbeWorld = plana::gameplay::GameWorld<
    plana::world::Reads<plana::world::FixedTime, plana::gameplay::PlayerInputs, plana::gameplay::PlayerComponent>,
    plana::world::Writes<StageOrderProbeResource>>;

void RecordProbeRun(ProbeWorld& World, std::string Name) {
    StageOrderProbeResource& Probe = World.GetResource<StageOrderProbeResource>();
    Probe.Ran.push_back(std::move(Name));
    Probe.SawResolvedInput = Probe.SawResolvedInput ||
        !World.GetResource<plana::gameplay::PlayerInputs>()
             .ForPlayer(plana::gameplay::PlayerComponent{.Slot = 0u})
             .ActiveContext.IsEmpty();
    Probe.AllDeltasPositive = Probe.AllDeltasPositive && World.GetResource<plana::world::FixedTime>().DeltaSec > 0.0f;
}

void ProbeInput(ProbeWorld& World) {
    RecordProbeRun(World, "stage_order_probe.input");
}

void ProbePrePhysics(ProbeWorld& World) {
    RecordProbeRun(World, "stage_order_probe.pre_physics");
}

void ProbePostPhysics(ProbeWorld& World) {
    RecordProbeRun(World, "stage_order_probe.post_physics");
}

class StageOrderProbeModule final : public plana::gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "stage_order_probe";
    }

    void OnRegisterComponents(plana::gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameResource<StageOrderProbeResource>();
    }

    void OnRegisterSystems(plana::gameplay::GameSystemRegistrar& Systems) override {
        Systems.Add({.Name = "stage_order_probe.input", .Stage = plana::world::SystemStage::Input}, ProbeInput);
        Systems.Add(
            {.Name = "stage_order_probe.pre_physics",
             .Stage = plana::world::SystemStage::PrePhysics,
             .After = {"gameplay.root_motion_handoff"},
             .Before = {"gameplay.ragdoll_activation"}},
            ProbePrePhysics
        );
        Systems.Add(
            {.Name = "stage_order_probe.post_physics", .Stage = plana::world::SystemStage::PostPhysics},
            ProbePostPhysics
        );
    }
};

template <typename T>
concept CanStepPhysics = requires(T& Physics, plana::physics::PhysicsStepWorld View) { Physics.Step(View, 0.0); };
template <typename T>
concept CanResetPhysics = requires(T& Physics) { Physics.ResetSimulationState(); };
template <typename T>
concept CanShutdownPhysics = requires(T& Physics) { Physics.Shutdown(); };
static_assert(CanStepPhysics<plana::physics::PhysicsWorld>);
static_assert(!CanStepPhysics<plana::gameplay::GamePhysics>);
static_assert(!CanResetPhysics<plana::gameplay::GamePhysics>);
static_assert(!CanShutdownPhysics<plana::gameplay::GamePhysics>);

using ReadTransformWorld = plana::gameplay::GameWorld<
    plana::world::Reads<plana::world::TransformComponent>,
    plana::world::Writes<plana::world::CameraComponent>>;
template <typename WorldType, typename ComponentType>
concept CanTryGet = requires(WorldType& View) { View.template TryGet<ComponentType>(plana::world::EntityId{}); };
template <typename WorldType, typename ComponentType>
concept CanAddComponent =
    requires(WorldType& View) { View.template AddOrReplace<ComponentType>(plana::world::EntityId{}); };
template <typename WorldType>
concept CanSpawn = requires(WorldType& View) { View.Spawn("x"); };
static_assert(std::is_same_v<
              decltype(std::declval<ReadTransformWorld&>()
                           .TryGet<plana::world::TransformComponent>(plana::world::EntityId{})),
              const plana::world::TransformComponent*>);
static_assert(
    std::is_same_v<
        decltype(std::declval<ReadTransformWorld&>().TryGet<plana::world::CameraComponent>(plana::world::EntityId{})),
        plana::world::CameraComponent*>
);
static_assert(!CanTryGet<ReadTransformWorld, plana::world::NameComponent>);
static_assert(!CanAddComponent<ReadTransformWorld, plana::world::CameraComponent>);
static_assert(!CanAddComponent<ReadTransformWorld, plana::world::TransformComponent>);
static_assert(!CanSpawn<ReadTransformWorld>);
static_assert(
    !CanSpawn<plana::gameplay::GameWorld<plana::world::Reads<>, plana::world::Writes<plana::world::NameComponent>>>
);

static_assert(plana::world::OwnedComponent<plana::anim::AnimatorRuntimeComponent>);
static_assert(!plana::world::OwnedComponent<plana::anim::AnimatorComponent>);
static_assert(std::is_same_v<
              decltype(std::declval<plana::world::World&>()
                           .TryGet<plana::anim::AnimatorRuntimeComponent>(plana::world::EntityId{})),
              const plana::anim::AnimatorRuntimeComponent*>);
static_assert(!CanAddComponent<plana::world::World, plana::anim::AnimatorRuntimeComponent>);
static_assert(CanAddComponent<plana::world::World, plana::anim::AnimatorComponent>);
static_assert(std::is_same_v<
              decltype(std::declval<plana::world::World&>()
                           .TryGet<plana::anim::AnimatorRuntimeComponent>(plana::anim::AnimationWrite, {})),
              plana::anim::AnimatorRuntimeComponent*>);

}  // namespace

TEST_CASE("Name-based writes refuse engine state one module owns", "[runtime][world]") {
    plana::world::World World;
    World.RegisterComponent<plana::anim::AnimatorRuntimeComponent>();
    const plana::world::EntityId Entity = World.Spawn("Hero");
    const plana::core::Result<void> Applied = World.ApplyEntityComponentsJson(
        Entity,
        plana::core::Json{{"AnimatorRuntime", {{"current_time_sec", 1.0}}}},
        plana::core::FieldFilter::All
    );
    REQUIRE_FALSE(Applied);
    CHECK(Applied.error().Code == plana::core::ErrorCode::Refused);
    CHECK(Applied.error().Message.find("AnimatorRuntime") != std::string::npos);
    CHECK(World.TryGet<plana::anim::AnimatorRuntimeComponent>(Entity) == nullptr);

    World.AddOrReplace<plana::anim::AnimatorRuntimeComponent>(plana::anim::AnimationWrite, Entity);
    const plana::core::Result<void> Removed = World.RemoveEntityComponentsByName(Entity, {"AnimatorRuntime"});
    REQUIRE_FALSE(Removed);
    CHECK(Removed.error().Code == plana::core::ErrorCode::Refused);
    CHECK(World.TryGet<plana::anim::AnimatorRuntimeComponent>(Entity) != nullptr);
}

TEST_CASE("Runtime runs engine and game module systems through one SystemScheduler", "[runtime][scheduler]") {
    using plana::world::SystemStage;
    using Names = std::vector<std::string>;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;

    StageOrderProbeModule Probe;
    REQUIRE(EngineRuntime.Initialize(Config, &Probe));

    const plana::world::SystemScheduler& Systems = EngineRuntime.GetSystemScheduler();
    CHECK(Systems.IsBuilt());
    CHECK(
        Systems.GetStageOrder(SystemStage::Input) ==
        Names{
            "world.sync_tick_start_transforms",
            "audio.update",
            "gameplay.end_player_joins",
            "gameplay.ui_actions",
            "gameplay.update_save_slots",
            "water.load_flows",
            "water.move_seas",
            "runtime.record_tick_start_poses",
            "runtime.sequences",
            "stage_order_probe.input",
        }
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::PrePhysics) ==
        Names{
            "navigation.follow_paths",
            "water.float_bodies",
            "gameplay.root_motion_handoff",
            "stage_order_probe.pre_physics",
            "gameplay.ragdoll_activation",
            "gameplay.kinematic_mover",
        }
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::Physics) ==
        Names{
            "physics.sync_from_world",
            "navigation.build_navmesh",
            "physics.step",
            "physics.sync_to_world",
            "world.sync_transforms",
            "gameplay.humanoid_post_physics",
            "anim.ragdoll_pose",
        }
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::PostPhysics) ==
        Names{"gameplay.follow_lag", "stage_order_probe.post_physics"}
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::Gameplay) ==
        Names{
            "gameplay.camera_rig",
            "world.sync_camera_transforms",
            "gameplay.camera_shake",
            "gameplay.interaction_candidates",
            "gameplay.interaction",
            "weather.update",
            "ai.perceive",
            "ai.run_behaviors",
        }
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::Animation) ==
        Names{
            "anim.prepare",
            "anim.state",
            "anim.trajectory",
            "anim.motion_matching",
            "anim.pose",
            "anim.adjust",
            "anim.spring_bone",
            "anim.finish",
            "world.sync_animated_transforms",
            "audio.footsteps",
            "audio.play_sounds",
            "audio.weather_sounds",
            "water.record_contacts",
            "water.raise_spray",
            "cloth.simulate",
            "render_extract.particles_step"
        }
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::StateTransition) ==
        Names{
            "audio.sound_settings",
            "gameplay.state_transition",
            "gameplay.despawn_on_exit",
            "gameplay.state_screens",
            "gameplay.apply_pause_exit",
            "gameplay.apply_state_exit",
            "gameplay.apply_state_enter",
            "render_extract.graphics_settings"
        }
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::FrameUpdate) ==
        Names{
            "world.sync_frame_transforms",
            "world.select_active_camera",
            "render_extract.camera_focus",
            "render_extract.particles_frame",
        }
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::Extract) ==
        Names{
            "gameplay.drawn_camera",
            "render_extract.view",
            "physics.debug_draw",
            "gameplay.skeleton_debug_draw",
            "gameplay.locomotion_debug_draw",
            "gameplay.player_start_debug_draw",
            "render_extract.extract",
        }
    );
    CHECK(Systems.GetStageOrder(SystemStage::Render).empty());

    REQUIRE(EngineRuntime.StepFrame());
    const auto* Seen = std::as_const(EngineRuntime.GetWorld()).TryGetResource<StageOrderProbeResource>();
    REQUIRE(Seen != nullptr);
    REQUIRE(Seen->Ran.size() >= 3);
    CHECK(
        Names(Seen->Ran.begin(), Seen->Ran.begin() + 3) ==
        Names{"stage_order_probe.input", "stage_order_probe.pre_physics", "stage_order_probe.post_physics"}
    );
    CHECK(Seen->SawResolvedInput);
    CHECK(EngineRuntime.GetWorld().HasResource<plana::gameplay::GamePhysics>());
    CHECK(EngineRuntime.GetWorld().HasResource<plana::world::FixedTime>());
    CHECK(EngineRuntime.GetWorld().HasResource<plana::gameplay::PlayerInputs>());

    const plana::core::Json SystemsJson = EngineRuntime.Inspect()["systems"];
    CHECK(SystemsJson["built"] == true);
    CHECK(SystemsJson["stages"]["Animation"][0]["name"] == "anim.prepare");
    CHECK(plana::test::ValueOf(SystemsJson["stages"]["Animation"][0]["run_count"].AsU64()) >= 1);
    CHECK(SystemsJson["stages"]["FrameUpdate"][1]["run_count"] == 1);
    CHECK(SystemsJson["stages"]["Extract"][0]["run_count"] == 1);

    const plana::render::RenderScene Captured = EngineRuntime.BuildWorldRenderScene();
    CHECK(Captured.Objects.empty());
    const plana::core::Json AfterCapture = EngineRuntime.Inspect()["systems"]["stages"];
    CHECK(AfterCapture["Extract"][0]["run_count"] == 2);
    CHECK(AfterCapture["FrameUpdate"][3]["name"] == "render_extract.particles_frame");
    CHECK(AfterCapture["FrameUpdate"][3]["run_count"] == 1);

    const plana::usize RanBeforePause = Seen->Ran.size();
    EngineRuntime.SetSimulationPaused(true);
    REQUIRE(EngineRuntime.StepFrames(5) == 5);
    CHECK(Seen->Ran.size() == RanBeforePause);
    EngineRuntime.RequestSimulationStep(1);
    REQUIRE(EngineRuntime.StepFrame());
    CHECK(Seen->Ran.size() == RanBeforePause + 3);
    EngineRuntime.SetSimulationPaused(false);
    CHECK(Seen->AllDeltasPositive);

    EngineRuntime.Shutdown();
    CHECK(EngineRuntime.GetSystemScheduler().GetSystemCount() == 0);

    CHECK_FALSE(EngineRuntime.GetWorld().HasResource<plana::gameplay::GamePhysics>());

    REQUIRE(EngineRuntime.Initialize(Config));
    CHECK(
        EngineRuntime.GetSystemScheduler().GetStageOrder(SystemStage::Input) ==
        Names{
            "world.sync_tick_start_transforms",
            "audio.update",
            "gameplay.end_player_joins",
            "gameplay.ui_actions",
            "gameplay.update_save_slots",
            "water.load_flows",
            "water.move_seas",
            "runtime.record_tick_start_poses",
            "runtime.sequences",
        }
    );
    CHECK(EngineRuntime.GetSystemScheduler().GetStageOrder(SystemStage::PostPhysics) == Names{"gameplay.follow_lag"});
    CHECK(
        EngineRuntime.GetSystemScheduler().GetStageOrder(SystemStage::Gameplay) ==
        Names{
            "gameplay.camera_rig",
            "world.sync_camera_transforms",
            "gameplay.camera_shake",
            "gameplay.interaction_candidates",
            "gameplay.interaction",
            "weather.update",
            "ai.perceive",
            "ai.run_behaviors",
        }
    );
    CHECK(EngineRuntime.StepFrame());
    EngineRuntime.Shutdown();
}

TEST_CASE("A Kinematic RigidBody follows its Transform moved before physics", "[runtime][physics][scheduler]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    // Whoever moves a kinematic body writes its Transform before physics.sync_from_world (a game's PrePhysics system;
    // here a before-ticks frame hook), and physics moves the Jolt body there instead of snapping the Transform back.
    plana::world::World& WorldRef = EngineRuntime.GetWorld();
    const plana::world::EntityId Platform = WorldRef.Spawn("MovingPlatform");
    WorldRef.AddOrReplace<plana::world::TransformComponent>(
        Platform,
        plana::world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 1.0, 0.0}}
    );
    WorldRef.AddOrReplace<plana::physics::RigidBodyComponent>(Platform).MotionKind =
        plana::physics::BodyMotionKind::Kinematic;
    WorldRef.AddOrReplace<plana::physics::ColliderComponent>(Platform);
    constexpr plana::f64 SpeedMps = 2.0;
    const plana::u64 MoveHook = EngineRuntime.RegisterFrameHook(
        plana::runtime::FrameHookPoint::BeforeTicks,
        [&](const plana::runtime::FrameContext& Context) {
            {
                auto Edited = WorldRef.Get<plana::world::TransformComponent>(Platform);
                Edited.Position.X += SpeedMps * Context.FixedDeltaSec;
                WorldRef.Set(Platform, Edited);
            }
        }
    );

    const plana::f64 FixedDeltaSec = Config.GetFixedTimestepSec();
    const plana::u64 TicksBefore = EngineRuntime.Inspect()["stats"]["sim_ticks_executed"].AsU64().value_or(0);
    for (plana::i32 Frame = 0; Frame < 30; ++Frame) {
        REQUIRE(EngineRuntime.StepFrame());
    }
    const plana::u64 Ticks = EngineRuntime.Inspect()["stats"]["sim_ticks_executed"].AsU64().value_or(0) - TicksBefore;
    REQUIRE(Ticks > 0u);

    const auto* Transform = WorldRef.TryGet<plana::world::TransformComponent>(Platform);
    REQUIRE(Transform != nullptr);
    CHECK(Transform->Position.X == Catch::Approx(SpeedMps * FixedDeltaSec * static_cast<double>(Ticks)).epsilon(0.02));
    CHECK(Transform->Position.Y == Catch::Approx(1.0));
    // The RigidBodyRuntime velocity of a kinematic body is the Jolt read-back of that motion.
    CHECK(
        WorldRef.Get<plana::physics::RigidBodyRuntimeComponent>(Platform).LinearVelocityMps.x ==
        Catch::Approx(2.0f).epsilon(0.02)
    );

    EngineRuntime.UnregisterFrameHook(MoveHook);
    EngineRuntime.Shutdown();
}

TEST_CASE("Fast forward scales the frame's game time by the play speed", "[runtime][time]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = false;
    REQUIRE(EngineRuntime.Initialize(Config));

    EngineRuntime.SetPlaySpeed(2.0);
    REQUIRE(EngineRuntime.StepFrame());
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    REQUIRE(EngineRuntime.StepFrame());
    const auto* Frame = EngineRuntime.GetWorld().TryGetResource<plana::world::FrameTime>();
    REQUIRE(Frame != nullptr);
    REQUIRE(Frame->DeltaSec > 0.0);
    CHECK(Frame->GameDeltaSec == Catch::Approx(Frame->DeltaSec * 2.0));

    EngineRuntime.Shutdown();
}

TEST_CASE("CLI headless execution entry point", "[runtime][cli]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::array<std::string_view, 4> Args = {"--frames", "10", "--seed", "0xABCD"};
    REQUIRE(plana::cli::RunCli(Args) == 0);

    const plana::test::ScopedLogLevels LogLevels;
    const std::array<std::string_view, 4> RunWithLogLevel = {"--log-level", "warn", "--log-level", "Physics=error"};
    REQUIRE(plana::cli::RunCli(RunWithLogLevel) == 0);
    CHECK(plana::core::Logger::GetMinLevel(plana::core::LogCategory::Render) == plana::core::LogLevel::Warn);
    CHECK(plana::core::Logger::GetMinLevel(plana::core::LogCategory::Physics) == plana::core::LogLevel::Error);

    const std::array<std::string_view, 1> BadArgs = {"--nonexistent-flag"};
    REQUIRE(plana::cli::RunCli(BadArgs) == 2);
    const std::array<std::string_view, 1> HelpArgs = {"--help"};
    REQUIRE(plana::cli::RunCli(HelpArgs) == 0);

#if defined(PLANA_HEADLESS_ONLY)
    const std::array<std::string_view, 3> WindowArgs = {"--window", "--frames", "1"};
    REQUIRE(plana::cli::RunCli(WindowArgs) != 0);
#else
    plana::runtime::Runtime WindowedRuntime;
    plana::runtime::RuntimeConfig WinConfig{};
    WinConfig.Mode = plana::runtime::RuntimeMode::Window;
    WinConfig.Graphics = plana::runtime::GraphicsMode::Off;
    WinConfig.Window.Title = "PlanaEngine Hidden Test";
    WinConfig.Window.Width = 640;
    WinConfig.Window.Height = 360;
    WinConfig.Window.Hidden = true;
    WinConfig.WorkerThreads = 2;
    WinConfig.MaxFrames = 3;

    REQUIRE(WindowedRuntime.Initialize(WinConfig));
    REQUIRE(WindowedRuntime.GetPlatform().GetNativeWindowHandle() != nullptr);
    const plana::runtime::RuntimeStats WinStats = plana::test::ValueOf(WindowedRuntime.Run());
    REQUIRE(WinStats.FramesExecuted == 3);
    const auto Snapshot = WindowedRuntime.Inspect();
    REQUIRE(Snapshot["mode"] == "Window");
    REQUIRE(Snapshot["platform"]["window_build_supported"] == true);
    WindowedRuntime.Shutdown();
#endif
}

namespace {

// Longer than a busy machine holds up a frame by itself, so that only a frame or stage with this stall takes this long.
constexpr std::chrono::milliseconds StallTime{500};
constexpr double StallMs = std::chrono::duration<double, std::milli>(StallTime).count();

plana::runtime::RuntimeStats RunWithStalledFirstFrame(plana::u64 WarmupFrames, plana::core::Json& OutSnapshot) {
    using plana::world::SystemStage;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 1;
    Config.MaxFrames = 6;
    Config.TimingWarmupFrames = WarmupFrames;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    plana::u64 Runs = 0;
    const plana::test::ScopedTestSystem Stall(
        EngineRuntime,
        {
            .Name = "test.stall",
            .Stage = SystemStage::PrePhysics,
            .Run = [&Runs](plana::world::SystemContext&) {
                if (Runs++ == 0) {
                    std::this_thread::sleep_for(StallTime);
                }
            },
        }
    );

    const plana::runtime::RuntimeStats Stats = plana::test::ValueOf(EngineRuntime.Run());
    OutSnapshot = EngineRuntime.CapturePerformanceSnapshot();
    EngineRuntime.Shutdown();
    return Stats;
}

}  // namespace

TEST_CASE("Runtime excludes timing warm-up frames from wall-clock and CPU stage aggregates", "[runtime][perf]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    constexpr auto PrePhysicsIndex = static_cast<plana::usize>(plana::world::SystemStage::PrePhysics);

    SECTION("Without warm-up the stalled first frame dominates the aggregates") {
        plana::core::Json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(0, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Stats.TimedFrames == 6);
        REQUIRE(Stats.MaxFrameTimeMs >= StallMs);
        REQUIRE(Stats.StageTimings[PrePhysicsIndex].MaxMs >= StallMs);
        REQUIRE(Snapshot["frame_wall_time_ms"]["warmup_frames"] == 0);
        REQUIRE(Snapshot["frame_wall_time_ms"]["timed_frames"] == 6);
    }

    SECTION("One warm-up frame removes the stall while every frame still executes") {
        plana::core::Json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(1, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Snapshot["sim_ticks_executed"] == 6);
        REQUIRE(Stats.TimedFrames == 5);
        REQUIRE(Stats.MaxFrameTimeMs < StallMs);
        REQUIRE(Stats.AverageFrameTimeMs == Catch::Approx(Stats.TotalWallTimeMs / 5.0));

        const plana::runtime::StageTimingStats& PrePhysics = Stats.StageTimings[PrePhysicsIndex];
        REQUIRE(PrePhysics.MaxMs < StallMs);
        REQUIRE(PrePhysics.AverageMs == Catch::Approx(PrePhysics.TotalMs / 5.0));

        REQUIRE(Snapshot["frames_executed"] == 6);
        REQUIRE(Snapshot["frame_wall_time_ms"]["warmup_frames"] == 1);
        REQUIRE(Snapshot["frame_wall_time_ms"]["timed_frames"] == 5);
        REQUIRE(plana::test::ValueOf(Snapshot["frame_wall_time_ms"]["max_ms"].AsF64()) < StallMs);
    }

    SECTION("Warm-up covering the whole run leaves the aggregates empty but keeps the last frame") {
        plana::core::Json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(10, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Stats.TimedFrames == 0);
        REQUIRE(Stats.TotalWallTimeMs == 0.0);
        REQUIRE(Stats.AverageFrameTimeMs == 0.0);
        REQUIRE(Stats.MaxFrameTimeMs == 0.0);
        REQUIRE(Stats.LastFrameTimeMs > 0.0);
        REQUIRE(Stats.StageTimings[PrePhysicsIndex].TotalMs == 0.0);
    }
}

TEST_CASE("Each fixed-tick stage's CPU time counts under that stage", "[runtime][perf]") {
    using plana::world::SystemStage;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));
    const plana::test::ScopedTestSystem Stall(
        EngineRuntime,
        {
            .Name = "test.input_stall",
            .Stage = SystemStage::Input,
            .Run = [](plana::world::SystemContext&) {
                std::this_thread::sleep_for(StallTime);
            },
        }
    );

    REQUIRE(EngineRuntime.StepFrame());
    const auto& Timings = EngineRuntime.GetStats().StageTimings;
    CHECK(Timings[static_cast<plana::usize>(SystemStage::Input)].LastMs >= StallMs);
    CHECK(Timings[static_cast<plana::usize>(SystemStage::PrePhysics)].LastMs < StallMs);
}

TEST_CASE("A frame stops when its system schedule does not build", "[runtime][scheduler]") {
    using plana::world::SystemStage;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));
    REQUIRE(EngineRuntime.StepFrame());
    const plana::u64 TicksBefore = EngineRuntime.GetSimTick();
    {
        const plana::test::ScopedTestSystem First(
            EngineRuntime,
            {
                .Name = "test.cycle_first",
                .Stage = SystemStage::PrePhysics,
                .After = {"test.cycle_second"},
                .Run = [](plana::world::SystemContext&) {},
            }
        );
        const plana::test::ScopedTestSystem Second(
            EngineRuntime,
            {
                .Name = "test.cycle_second",
                .Stage = SystemStage::PrePhysics,
                .After = {"test.cycle_first"},
                .Run = [](plana::world::SystemContext&) {},
            }
        );
        CHECK_FALSE(EngineRuntime.StepFrame());
        CHECK(EngineRuntime.GetSimTick() == TicksBefore);
    }
    CHECK(EngineRuntime.StepFrame());
    CHECK(EngineRuntime.GetSimTick() == TicksBefore + 1u);
}

TEST_CASE("Runtime counts long frames and perf_inspect reports them", "[runtime][perf][agent]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 1;
    Config.MaxFrames = 6;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));
    REQUIRE(EngineRuntime.GetLongFrameThresholdMs() == Catch::Approx(25.0));

    EngineRuntime.RegisterFrameHook(
        plana::runtime::FrameHookPoint::BeforeTicks,
        [](const plana::runtime::FrameContext& Context) {
            if (Context.FrameIndex == 1 || Context.FrameIndex == 3) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
        }
    );
    const plana::runtime::RuntimeStats Stats = plana::test::ValueOf(EngineRuntime.Run());
    REQUIRE(Stats.LongFrames >= 2);
    REQUIRE(Stats.LongFrames <= Stats.TimedFrames);

    plana::agent::EditorCommandRegistry Commands(EngineRuntime);
    plana::agent::AgentDispatcher Dispatcher(Commands, "test");
    const plana::core::Json Performance = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "perf_inspect"},
        {"params", plana::core::Json::MakeObject()},
    });
    REQUIRE(Performance.Contains("result"));
    const plana::core::Json& Result = Performance["result"];
    REQUIRE(Result["frame_wall_time_ms"]["long_frames"] == Stats.LongFrames);
    REQUIRE(
        plana::test::ValueOf(Result["frame_wall_time_ms"]["long_frame_threshold_ms"].AsF64()) == Catch::Approx(25.0)
    );
    REQUIRE(Result["gpu"]["graphics_active"] == false);
    REQUIRE(Result["frame_wall_time_ms"]["recent_frames"] == Stats.TimedFrames);
    REQUIRE(plana::test::ValueOf(Result["frame_wall_time_ms"]["recent_p99_ms"].AsF64()) >= 40.0);
    REQUIRE(plana::test::ValueOf(Result["slowest_recent_frame"]["wall_ms"].AsF64()) >= 40.0);
    REQUIRE(Result["audio_output"].Contains("underrun_frames"));
    REQUIRE(plana::test::ValueOf(Result["memory"]["process_mb"].AsF64()) > 1.0);
    REQUIRE_FALSE(Result["memory"].Contains("gpu_used_mb"));

    REQUIRE(EngineRuntime.GetStats().LongFrames == Stats.LongFrames);

    REQUIRE(Dispatcher
                .ExecuteRequest({
                    {"jsonrpc", "2.0"},
                    {"id", 3},
                    {"method", "perf_reset"},
                    {"params", plana::core::Json::MakeObject()},
                })
                .Contains("result"));
    const plana::core::Json AfterReset = EngineRuntime.CapturePerformanceSnapshot();
    REQUIRE(AfterReset["frame_wall_time_ms"]["recent_frames"] == 0);
    REQUIRE(AfterReset["slowest_recent_frame"].IsNull());

    const plana::core::Json BadTop = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "perf_inspect"},
        {"params", {{"top_systems", "no"}}},
    });
    REQUIRE(BadTop.Contains("error"));

    const plana::core::Json Audio = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "engine_state"},
        {"params", {{"subsystem", "audio"}}},
    });
    REQUIRE(Audio.Contains("result"));
    REQUIRE(Audio["result"]["subsystem"] == "plana::audio::AudioEngine");
    REQUIRE(Audio["result"]["output_ring"].Contains("underrun_frames"));

    EngineRuntime.Shutdown();
}

TEST_CASE("CLI --warmup-frames extends a bounded run", "[runtime][cli][perf]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::array<std::string_view, 4> Args = {"--frames", "4", "--warmup-frames", "2"};
    REQUIRE(plana::cli::RunCli(Args) == 0);
}

namespace {

[[nodiscard]] plana::u64 CountHotReloadsAfterEdit(
    std::optional<plana::u32> PollIntervalMs,
    const char* Stem,
    bool FullReload = false
) {
    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath(Stem);
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "tuning", Ec);
    std::ofstream(TemporaryContent / "tuning" / "spring_bone.json") << R"({"schema_version":1,"values":{}})";

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    Config.HotReloadPollIntervalMs = PollIntervalMs;
    REQUIRE(Engine.Initialize(Config));

    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://tuning/spring_bone.json",
        R"({"schema_version":1,"values":{"reference_rate_hz":20.0}})"
    ));
    if (FullReload) {
        Engine.RequestFullReload();
    }
    REQUIRE(Engine.StepFrame());
    const plana::u64 Applied = Engine.GetStats().HotReloadEventsApplied;

    Engine.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
    return Applied;
}

}  // namespace

TEST_CASE("Hot Reload poll interval is configurable and defaults to every frame headless", "[runtime][hotreload]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    SECTION("Default headless polling applies an on-disk edit on the next frame") {
        REQUIRE(CountHotReloadsAfterEdit(std::nullopt, "plana_poll_default") == 1u);
    }
    SECTION("A long interval defers polling past the first frame") {
        REQUIRE(CountHotReloadsAfterEdit(3'600'000u, "plana_poll_deferred") == 0u);
    }
    SECTION("Reload all polls on the next frame even inside a long interval") {
        REQUIRE(CountHotReloadsAfterEdit(3'600'000u, "plana_poll_full_reload", true) == 1u);
    }
}

TEST_CASE("A config that is invalid at start is loaded once it is corrected", "[runtime][hotreload]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Content("plana_corrected_config");
    std::filesystem::create_directories(Content.Path / "tuning");
    std::ofstream(Content.Path / "tuning" / "spring_bone.json") << "{ not json";

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-corrected-config");
    Config.ContentRootDirectory = Content.Path.generic_string();
    Config.EnableHotReload = true;
    REQUIRE(Engine.Initialize(Config));
    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://tuning/spring_bone.json",
        R"({"schema_version":1,"values":{"reference_rate_hz":20.0}})"
    ));
    REQUIRE(Engine.StepFrame());
    const plana::core::Json Values = Engine.GetWorld().TuningToJson("spring_bone", plana::core::FieldFilter::Saved);
    CHECK(Values["reference_rate_hz"] == 20.0);
    Engine.Shutdown();
}

TEST_CASE("Runtime sets the FixedTime and FrameTime resources for every tick and frame", "[runtime][time]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));
    const plana::world::World& ReadWorld = std::as_const(EngineRuntime.GetWorld());
    const auto Fixed = [&ReadWorld]() -> const plana::world::FixedTime& {
        const auto* const Time = ReadWorld.TryGetResource<plana::world::FixedTime>();
        REQUIRE(Time != nullptr);
        return *Time;
    };
    const auto Frame = [&ReadWorld]() -> const plana::world::FrameTime& {
        const auto* const Time = ReadWorld.TryGetResource<plana::world::FrameTime>();
        REQUIRE(Time != nullptr);
        return *Time;
    };
    constexpr plana::f64 Step = 1.0 / 60.0;

    CHECK(Fixed().StepSec == Step);
    CHECK(Fixed().Deterministic);
    CHECK(ReadWorld.HasResource<plana::gameplay::PlayerInputs>());

    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(EngineRuntime.StepFrame());
    CHECK(Fixed().Tick == 1u);
    CHECK(Fixed().DeltaSec == static_cast<plana::f32>(Step));
    CHECK(Fixed().Speed == 1.0);
    CHECK(Fixed().RealTime);
    CHECK_FALSE(Fixed().IsPaused());
    CHECK(Frame().DeltaSec == Step);
    CHECK(Frame().GameDeltaSec == Step);

    EngineRuntime.SetPlaySpeed(0.5);
    REQUIRE(EngineRuntime.StepFrame());
    CHECK(Fixed().Speed == 0.5);
    CHECK(Fixed().DeltaSec == static_cast<plana::f32>(Step * 0.5));
    CHECK_FALSE(Fixed().RealTime);
    CHECK(Frame().GameDeltaSec == Step * 0.5);
    EngineRuntime.SetPlaySpeed(1.0);

    EngineRuntime.SetSimulationPaused(true);
    REQUIRE(EngineRuntime.StepFrame());
    CHECK(Fixed().IsPaused());
    CHECK(Fixed().Speed == 0.0);
    CHECK_FALSE(Fixed().RealTime);
    CHECK(Frame().GameDeltaSec == 0.0);

    EngineRuntime.RequestSimulationStep(1);
    REQUIRE(EngineRuntime.StepFrame());
    CHECK(Fixed().DeltaSec == static_cast<plana::f32>(Step));
    CHECK(Frame().GameDeltaSec == Step);
    EngineRuntime.Shutdown();
}
