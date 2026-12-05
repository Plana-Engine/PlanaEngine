#include <array>
#include <atomic>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <concepts>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/cli/CliApp.h"
#include "plana/core/Log.h"
#include "plana/core/Memory.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/Platform.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

TEST_CASE("Platform Headless synthetic InputFrame injection and button transitions", "[platform][input]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::platform::Platform PlatformLayer;
    plana::platform::PlatformConfig Config{};
    Config.Mode = plana::platform::PlatformMode::Headless;
    REQUIRE(PlatformLayer.Initialize(Config));

    plana::platform::InputFrame Frame0{};
    Frame0.SetButtonDown(plana::platform::InputButton::Jump, true);
    Frame0.SetButtonDown(plana::platform::InputButton::MoveForward, true);
    PlatformLayer.InjectInput(Frame0);

    plana::platform::InputFrame Frame1{};
    Frame1.SetButtonDown(plana::platform::InputButton::Jump, true);
    PlatformLayer.InjectInput(Frame1);

    plana::platform::InputFrame Frame2{};
    Frame2.SetButtonDown(plana::platform::InputButton::Jump, false);
    PlatformLayer.InjectInput(Frame2);

    const auto Out0 = PlatformLayer.PollEvents(0, 1.0f / 60.0f);
    REQUIRE(Out0.IsDown(plana::platform::InputButton::Jump));
    REQUIRE(Out0.WasPressed(plana::platform::InputButton::Jump));
    REQUIRE(!Out0.WasReleased(plana::platform::InputButton::Jump));

    const auto Out1 = PlatformLayer.PollEvents(1, 1.0f / 60.0f);
    REQUIRE(Out1.IsDown(plana::platform::InputButton::Jump));
    REQUIRE(!Out1.WasPressed(plana::platform::InputButton::Jump));
    REQUIRE(Out1.WasReleased(plana::platform::InputButton::MoveForward));

    const auto Out2 = PlatformLayer.PollEvents(2, 1.0f / 60.0f);
    REQUIRE(!Out2.IsDown(plana::platform::InputButton::Jump));
    REQUIRE(Out2.WasReleased(plana::platform::InputButton::Jump));

    PlatformLayer.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Free camera ascends/descends with RMB + E/Q only", "[runtime][input]") {
    using namespace plana;
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Config{};
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 1;

    runtime::Runtime EngineRuntime;
    REQUIRE(EngineRuntime.Initialize(Config));
    EngineRuntime.ClearWorldScene("free_camera_test");
    EngineRuntime.SetFreeCameraEnabled(true);

    world::World& RuntimeWorld = EngineRuntime.GetWorld();
    const world::EntityId Camera = RuntimeWorld.CreateEntity("FreeCamera");
    RuntimeWorld.AddOrReplace<world::NameComponent>(
        Camera,
        world::NameComponent{.Name = "FreeCamera", .Tag = "FreeCamera"}
    );
    RuntimeWorld.AddOrReplace<world::TransformComponent>(Camera);
    RuntimeWorld.AddOrReplace<world::CameraComponent>(Camera);

    const auto StepWithKeys = [&](bool RightMouse, std::initializer_list<platform::KeyCode> Keys) {
        const f64 Before = RuntimeWorld.TryGet<world::TransformComponent>(Camera)->Position.Y;
        platform::InputFrame Frame{};
        Frame.SetButtonDown(platform::InputButton::SecondaryAction, RightMouse);
        for (const platform::KeyCode Key : Keys) {
            Frame.SetKeyDown(Key, true);
        }
        EngineRuntime.GetPlatform().InjectInput(Frame);
        REQUIRE(EngineRuntime.StepFrame());
        return RuntimeWorld.TryGet<world::TransformComponent>(Camera)->Position.Y - Before;
    };

    CHECK(StepWithKeys(true, {platform::KeyCode::KeyE}) > 1e-4);
    CHECK(StepWithKeys(false, {platform::KeyCode::KeyE}) == Catch::Approx(0.0));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ}) < -1e-4);
    CHECK(StepWithKeys(false, {platform::KeyCode::KeyQ}) == Catch::Approx(0.0));

    // Numpad 9/7 and Page Up/Down are not bound by default.
    for (const platform::KeyCode Key :
         {platform::KeyCode::Numpad9,
          platform::KeyCode::PageUp,
          platform::KeyCode::Numpad7,
          platform::KeyCode::PageDown}) {
        INFO("Unbound key: " << platform::KeyCodeToString(Key));
        CHECK(StepWithKeys(true, {Key}) == Catch::Approx(0.0));
    }

    // Legacy Space / Left Ctrl bindings no longer move the viewport camera vertically.
    CHECK(StepWithKeys(true, {platform::KeyCode::Space}) == Catch::Approx(0.0));
    platform::InputFrame Legacy{};
    Legacy.SetButtonDown(platform::InputButton::SecondaryAction, true);
    Legacy.SetButtonDown(platform::InputButton::Jump, true);
    Legacy.SetButtonDown(platform::InputButton::Crouch, true);
    const f64 LegacyBefore = RuntimeWorld.TryGet<world::TransformComponent>(Camera)->Position.Y;
    EngineRuntime.GetPlatform().InjectInput(Legacy);
    REQUIRE(EngineRuntime.StepFrame());
    CHECK(RuntimeWorld.TryGet<world::TransformComponent>(Camera)->Position.Y == Catch::Approx(LegacyBefore));

    // Numpad keys round-trip through the agent-facing key-name parser.
    platform::KeyCode Parsed = platform::KeyCode::Count;
    REQUIRE(platform::TryParseKeyCode("Numpad7", Parsed));
    CHECK(Parsed == platform::KeyCode::Numpad7);

    // Bindings are data-driven: a live JSON patch of the "FreeCamera" context rebinds fly_up with no rebuild.
    std::string PatchError;
    REQUIRE(EngineRuntime.GetInputActions().PatchFromJson(
        nlohmann::json::parse(R"({"contexts": {"FreeCamera": {"actions": {"fly_up": "KeyR"}}}})"),
        PatchError
    ));
    CHECK(PatchError.empty());
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyR}) > 1e-4);
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyE}) == Catch::Approx(0.0));
    CHECK(StepWithKeys(true, {platform::KeyCode::KeyQ}) < -1e-4);

    EngineRuntime.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Runtime executes explicit 8-stage pipeline deterministically in Headless mode", "[runtime]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    using plana::runtime::FrameStage;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 2;
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.MaxFrames = 10;
    Config.DeterministicClock = true;

    REQUIRE(EngineRuntime.Initialize(Config));

    std::vector<FrameStage> RecordedStages;
    std::atomic<plana::u64> ParallelPhysicsWork{0};

    const std::array<FrameStage, 8> AllStages = {
        FrameStage::Input,
        FrameStage::PrePhysics,
        FrameStage::Physics,
        FrameStage::TransformSync,
        FrameStage::PostPhysics,
        FrameStage::Animation,
        FrameStage::RenderSync,
        FrameStage::Render,
    };

    for (FrameStage Stage : AllStages) {
        EngineRuntime.RegisterStageCallback(
            Stage,
            [Stage, &RecordedStages, &ParallelPhysicsWork](
                const plana::runtime::FrameContext& Context,
                plana::core::JobSystem& Jobs,
                plana::core::LinearAllocator& FrameArena
            ) {
                (void)Context;
                RecordedStages.push_back(Stage);

                auto Scratch = FrameArena.AllocateSpan<plana::u64>(64);
                REQUIRE(Scratch.size() == 64);

                if (Stage == FrameStage::Physics) {
                    auto Handle = Jobs.ParallelFor(64, 16, [&](plana::u32) {
                        ParallelPhysicsWork.fetch_add(1, std::memory_order_relaxed);
                    });
                    Jobs.Wait(Handle);
                }
            }
        );
    }

    const auto Stats = EngineRuntime.Run();
    REQUIRE(Stats.FramesExecuted == 10);
    REQUIRE(Stats.SimTicksExecuted == 10);
    REQUIRE(ParallelPhysicsWork.load() == 640);
    REQUIRE(RecordedStages.size() == 80);

    for (plana::usize FrameIndex = 0; FrameIndex < 10; ++FrameIndex) {
        for (plana::usize StageIndex = 0; StageIndex < AllStages.size(); ++StageIndex) {
            REQUIRE(RecordedStages[FrameIndex * 8 + StageIndex] == AllStages[StageIndex]);
        }
    }

    const nlohmann::json Snapshot = EngineRuntime.Inspect();
    REQUIRE(Snapshot["mode"] == "Headless");
    REQUIRE(Snapshot["stats"]["frames_executed"] == 10);
    REQUIRE(Snapshot["stats"]["sim_ticks_executed"] == 10);

    // Per-stage CPU timings are part of Inspect() so `--inspect` runs can attribute frame time.
    const nlohmann::json& StageMs = Snapshot["stats"]["cpu_stages_ms"];
    REQUIRE(StageMs.is_object());
    REQUIRE(StageMs.size() == AllStages.size());
    for (FrameStage Stage : AllStages) {
        const char* StageName = plana::runtime::FrameStageToString(Stage);
        REQUIRE(StageMs.contains(StageName));
        const nlohmann::json& Entry = StageMs[StageName];
        REQUIRE(Entry["avg_ms"].get<double>() >= 0.0);
        REQUIRE(Entry["max_ms"].get<double>() >= Entry["last_ms"].get<double>());
    }
    REQUIRE(StageMs["Physics"]["max_ms"].get<double>() > 0.0);

    EngineRuntime.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

// Counts lifecycle calls so tests can assert what a failed Runtime::Initialize unwound.
class LifecycleProbeModule final : public plana::gameplay::IGameModule {
public:
    explicit LifecycleProbeModule(bool InInitializeResult)
        : InitializeResult(InInitializeResult) {}

    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "lifecycle_probe";
    }

    bool OnInitialize(plana::gameplay::GameModuleContext& Context) override {
        (void)Context;
        ++InitializeCalls;
        return InitializeResult;
    }

    void OnShutdown(plana::gameplay::GameModuleContext& Context) override {
        (void)Context;
        ++ShutdownCalls;
    }

    int InitializeCalls = 0;
    int ShutdownCalls = 0;

private:
    bool InitializeResult = true;
};

}  // namespace

TEST_CASE("Runtime::Initialize failure unwinds every started subsystem and stays re-initializable", "[runtime]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;

    SECTION("a game module that rejects OnInitialize is not shut down, engine subsystems are") {
        LifecycleProbeModule Rejecting(false);
        Config.GameModule = &Rejecting;
        REQUIRE_FALSE(EngineRuntime.Initialize(Config));
        CHECK_FALSE(EngineRuntime.IsInitialized());
        CHECK_FALSE(EngineRuntime.GetPhysics().IsInitialized());
        CHECK(EngineRuntime.GetTuningRegistry().GetEntries().empty());
        CHECK(Rejecting.InitializeCalls == 1);
        CHECK(Rejecting.ShutdownCalls == 0);

        LifecycleProbeModule Accepting(true);
        Config.GameModule = &Accepting;
        REQUIRE(EngineRuntime.Initialize(Config));
        CHECK(EngineRuntime.GetPhysics().IsInitialized());
        CHECK(EngineRuntime.StepFrame());
        EngineRuntime.Shutdown();
        CHECK(Accepting.ShutdownCalls == 1);
    }

#if defined(PLANA_HEADLESS_ONLY)
    SECTION("a failure after the game module initialized shuts the module and physics down") {
        // Window mode cannot come up in a PLANA_HEADLESS_ONLY binary, so the platform stage fails
        // deterministically after physics and the game module are already initialized.
        LifecycleProbeModule Accepting(true);
        Config.Mode = plana::runtime::RuntimeMode::Window;
        Config.GameModule = &Accepting;
        REQUIRE_FALSE(EngineRuntime.Initialize(Config));
        CHECK_FALSE(EngineRuntime.IsInitialized());
        CHECK_FALSE(EngineRuntime.GetPhysics().IsInitialized());
        CHECK(Accepting.InitializeCalls == 1);
        CHECK(Accepting.ShutdownCalls == 1);
    }
#endif

    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Runtime::Initialize puts every tuning domain back to its code defaults", "[runtime][tuning]") {
    // An empty content root has no config files, so after a restart every domain must hold its code defaults
    // again, not the values the previous run patched in.
    const std::filesystem::path EmptyContent = plana::test::MakeUniqueTemporaryPath("plana_tuning_reset_content");
    std::filesystem::create_directories(EmptyContent);

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = EmptyContent.generic_string();
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    const auto InspectAllWithoutRevisions = [&EngineRuntime]() {
        nlohmann::json Values = nlohmann::json::object();
        for (const plana::world::TuningDomainEntry& Entry : EngineRuntime.GetTuningRegistry().GetEntries()) {
            nlohmann::json Domain = Entry.InspectFunction();
            Domain.erase("revision");
            Values[Entry.Name] = std::move(Domain);
        }
        return Values;
    };
    const nlohmann::json Defaults = InspectAllWithoutRevisions();

    std::string Error;
    REQUIRE(EngineRuntime.GetPhysics().GetCharacterTuning().PatchFromJson({{"walk_speed_mps", 3.5}}, Error));
    REQUIRE(EngineRuntime.GetPhysics().GetVehicleTuning().PatchFromJson({{"chassis_mass_kg", 2500.0}}, Error));
    REQUIRE(EngineRuntime.GetTuning().PatchFromJson({{"simulation_speed_scale", 0.5}}, Error));
    REQUIRE(InspectAllWithoutRevisions() != Defaults);

    EngineRuntime.Shutdown();
    REQUIRE(EngineRuntime.Initialize(Config));
    CHECK(InspectAllWithoutRevisions() == Defaults);
    EngineRuntime.Shutdown();

    std::error_code RemoveError;
    std::filesystem::remove_all(EmptyContent, RemoveError);
}

namespace {

// Registers one game system per engine anchor and records the order they run in.
class StageOrderProbeModule final : public plana::gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "stage_order_probe";
    }

    bool OnRegisterSystems(plana::gameplay::GameSystemRegistrar& Systems, std::string& OutError) override {
        // Names outside the module's own prefix are refused.
        std::string PrefixError;
        RejectedForeignName = !Systems.Add(
            plana::gameplay::GameSystemDescription{
                .Name = "physics.extra",
                .Stage = plana::gameplay::GameSystemStage::Input,
                .Run = [](plana::gameplay::GameModuleContext& /*Context*/,
                          const plana::gameplay::GameStepInfo& /*Step*/) {},
            },
            PrefixError
        );
        const auto Add = [&](const std::string& Name,
                             plana::gameplay::GameSystemStage Stage,
                             std::vector<std::string> After,
                             std::vector<std::string> Before) {
            plana::gameplay::GameSystemDescription Description{};
            Description.Name = Name;
            Description.Stage = Stage;
            Description.After = std::move(After);
            Description.Before = std::move(Before);
            Description.Run =
                [this,
                 Name](plana::gameplay::GameModuleContext& /*Context*/, const plana::gameplay::GameStepInfo& Step) {
                    Ran.push_back(Name);
                    LastSimTick = Step.SimTick;
                    SawResolvedInput = SawResolvedInput || Step.ResolvedInput != nullptr;
                    AllDeltasPositive = AllDeltasPositive && Step.DeltaSec > 0.0;
                };
            return Systems.Add(std::move(Description), OutError);
        };
        return Add("stage_order_probe.input", plana::gameplay::GameSystemStage::Input, {}, {}) &&
            Add("stage_order_probe.pre_physics",
                plana::gameplay::GameSystemStage::PrePhysics,
                {"runtime.root_motion_handoff"},
                {"runtime.ragdoll_activation"}) &&
            Add("stage_order_probe.post_physics",
                plana::gameplay::GameSystemStage::PostPhysics,
                {},
                {"runtime.humanoid_post_physics"});
    }

    std::vector<std::string> Ran;
    plana::u64 LastSimTick = 0;
    bool RejectedForeignName = false;
    bool AllDeltasPositive = true;
    bool SawResolvedInput = false;
};

// Game code gets GamePhysics, not PhysicsWorld: it can query and push bodies but never step, sync, reset or shut down
// the simulation, nor edit tuning stores (compile-time guarantee).
template <typename T>
concept CanStepPhysics = requires(T& Physics, plana::world::World& TargetWorld) { Physics.Step(TargetWorld, 0.0); };
template <typename T>
concept CanResetPhysics = requires(T& Physics) { Physics.ResetSimulationState(); };
template <typename T>
concept CanShutdownPhysics = requires(T& Physics) { Physics.Shutdown(); };
template <typename T>
concept CanEditVehicleTuning = requires(T& Physics) {
    { Physics.GetVehicleTuning() } -> std::same_as<plana::physics::VehicleTuningStore&>;
};
static_assert(CanStepPhysics<plana::physics::PhysicsWorld>);
static_assert(!CanStepPhysics<plana::gameplay::GamePhysics>);
static_assert(!CanResetPhysics<plana::gameplay::GamePhysics>);
static_assert(!CanShutdownPhysics<plana::gameplay::GamePhysics>);
static_assert(CanEditVehicleTuning<plana::physics::PhysicsWorld>);
static_assert(!CanEditVehicleTuning<plana::gameplay::GamePhysics>);
static_assert(std::is_same_v<decltype(plana::gameplay::GameModuleContext::Physics), plana::gameplay::GamePhysics>);

}  // namespace

TEST_CASE("Runtime runs engine and game module systems through one SystemScheduler", "[runtime][scheduler]") {
    using plana::world::SystemStage;
    using Names = std::vector<std::string>;

    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;

    StageOrderProbeModule Probe;
    Config.GameModule = &Probe;
    REQUIRE(EngineRuntime.Initialize(Config));

    const plana::world::SystemScheduler& Systems = EngineRuntime.GetSystems();
    CHECK(Systems.IsBuilt());
    CHECK(
        Systems.GetStageOrder(SystemStage::Input) ==
        Names{"audio.update", "runtime.timeline", "runtime.player_character_input", "stage_order_probe.input"}
    );
    CHECK(
        Systems.GetStageOrder(SystemStage::PrePhysics) ==
        Names{
            "runtime.root_motion_handoff",
            "stage_order_probe.pre_physics",
            "runtime.ragdoll_activation",
            "world.kinematic_motion",
            "physics.sync_from_world",
        }
    );
    CHECK(Systems.GetStageOrder(SystemStage::Physics) == Names{"physics.step"});
    CHECK(Systems.GetStageOrder(SystemStage::TransformSync) == Names{"physics.sync_to_world", "world.sync_transforms"});
    CHECK(
        Systems.GetStageOrder(SystemStage::PostPhysics) ==
        Names{
            "stage_order_probe.post_physics",
            "runtime.humanoid_post_physics",
            "runtime.camera_rig",
        }
    );
    CHECK(Systems.GetStageOrder(SystemStage::Animation) == Names{"anim.step", "world.particles"});
    CHECK(
        Systems.GetStageOrder(SystemStage::RenderSync) ==
        Names{"runtime.camera_focus", "world.particle_frame", "runtime.render_extract"}
    );
    CHECK(Systems.GetStageOrder(SystemStage::Render).empty());

    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(Probe.Ran.size() >= 3);
    CHECK(
        Names(Probe.Ran.begin(), Probe.Ran.begin() + 3) ==
        Names{"stage_order_probe.input", "stage_order_probe.pre_physics", "stage_order_probe.post_physics"}
    );
    CHECK(Probe.SawResolvedInput);
    CHECK(Probe.RejectedForeignName);
    CHECK_FALSE(Systems.HasSystem("physics.extra"));
    CHECK(EngineRuntime.GetWorld().HasResource<plana::gameplay::GameModuleContext>());
    CHECK(EngineRuntime.GetWorld().HasResource<plana::gameplay::GameStepInfo>());

    const nlohmann::json SystemsJson = EngineRuntime.Inspect()["systems"];
    CHECK(SystemsJson["built"].get<bool>());
    CHECK(SystemsJson["stages"]["Animation"][0]["name"] == "anim.step");
    CHECK(SystemsJson["stages"]["Animation"][0]["run_count"].get<plana::u64>() >= 1);
    CHECK(SystemsJson["stages"]["RenderSync"][1]["run_count"].get<plana::u64>() == 1);

    // Paused ticks never reach game systems (engine systems still run them with dt 0); a requested single
    // step runs them once at normal speed.
    const plana::usize RanBeforePause = Probe.Ran.size();
    EngineRuntime.SetSimulationPaused(true);
    REQUIRE(EngineRuntime.StepFrames(5) == 5);
    CHECK(Probe.Ran.size() == RanBeforePause);
    EngineRuntime.RequestSimulationStep(1);
    REQUIRE(EngineRuntime.StepFrame());
    CHECK(Probe.Ran.size() == RanBeforePause + 3);
    EngineRuntime.SetSimulationPaused(false);
    CHECK(Probe.AllDeltasPositive);

    EngineRuntime.Shutdown();
    CHECK(EngineRuntime.GetSystems().GetSystemCount() == 0);

    CHECK_FALSE(EngineRuntime.GetWorld().HasResource<plana::gameplay::GameModuleContext>());

    // Without a game module only the engine systems are scheduled.
    Config.GameModule = nullptr;
    REQUIRE(EngineRuntime.Initialize(Config));
    CHECK(
        EngineRuntime.GetSystems().GetStageOrder(SystemStage::Input) ==
        Names{"audio.update", "runtime.timeline", "runtime.player_character_input"}
    );
    CHECK(
        EngineRuntime.GetSystems().GetStageOrder(SystemStage::PostPhysics) ==
        Names{"runtime.humanoid_post_physics", "runtime.camera_rig"}
    );
    CHECK(EngineRuntime.StepFrame());
    EngineRuntime.Shutdown();

    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "KinematicMotion drives a Kinematic RigidBody through the scheduled systems",
    "[runtime][physics][scheduler]"
) {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.WorkerThreads = 2;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    // KinematicMotion is the one way to move a kinematic body: world.kinematic_motion integrates it before
    // physics.sync_from_world, so physics.sync_to_world reads back the moved body instead of snapping it back.
    plana::world::World& WorldRef = EngineRuntime.GetWorld();
    const plana::world::EntityId Platform = WorldRef.CreateEntity("MovingPlatform");
    WorldRef.AddOrReplace<plana::world::TransformComponent>(Platform).Position =
        plana::core::WorldPosition64{0.0, 1.0, 0.0};
    WorldRef.AddOrReplace<plana::physics::RigidBodyComponent>(Platform).MotionKind =
        plana::physics::BodyMotionKind::Kinematic;
    WorldRef.AddOrReplace<plana::physics::ColliderComponent>(Platform);
    WorldRef.AddOrReplace<plana::world::KinematicMotionComponent>(Platform).LinearVelocity =
        plana::core::Vec3{2.0f, 0.0f, 0.0f};

    const plana::f64 FixedDeltaSec = Config.FixedTimestepSec;
    const plana::u64 TicksBefore = EngineRuntime.Inspect()["stats"]["sim_ticks_executed"].get<plana::u64>();
    for (int Frame = 0; Frame < 30; ++Frame) {
        REQUIRE(EngineRuntime.StepFrame());
    }
    const plana::u64 Ticks = EngineRuntime.Inspect()["stats"]["sim_ticks_executed"].get<plana::u64>() - TicksBefore;
    REQUIRE(Ticks > 0u);

    const auto* Transform = WorldRef.TryGet<plana::world::TransformComponent>(Platform);
    REQUIRE(Transform != nullptr);
    CHECK(Transform->Position.X == Catch::Approx(2.0 * FixedDeltaSec * static_cast<double>(Ticks)).epsilon(0.02));
    CHECK(Transform->Position.Y == Catch::Approx(1.0));
    // The RigidBody velocity of a kinematic body is the Jolt read-back of that motion.
    CHECK(
        WorldRef.TryGet<plana::physics::RigidBodyComponent>(Platform)->LinearVelocity.x ==
        Catch::Approx(2.0f).epsilon(0.02)
    );

    EngineRuntime.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("CLI argument parser and headless execution entry point", "[cli]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    const std::array<std::string_view, 7> Args = {
        "--headless",
        "--frames",
        "10",
        "--seed",
        "0xABCD",
        "--threads",
        "2",
    };
    const auto Parsed = plana::cli::ParseArgs(Args);
    REQUIRE(Parsed.Ok);
    REQUIRE(Parsed.Options.Mode == plana::runtime::RuntimeMode::Headless);
    REQUIRE(Parsed.Options.Frames == 10);
    REQUIRE(Parsed.Options.Seed == 0xABCDULL);
    REQUIRE(Parsed.Options.WorkerThreads == 2);

    REQUIRE(plana::cli::RunCli(Args) == 0);

    const std::array<std::string_view, 1> BadArgs = {"--nonexistent-flag"};
    REQUIRE(!plana::cli::ParseArgs(BadArgs).Ok);
    REQUIRE(plana::cli::RunCli(BadArgs) != 0);

    // Order-independent explicit flags when combined with --devtools
    const std::array<std::string_view, 4> HeadlessBeforeDevTools = {
        "--headless",
        "--scene",
        "cube",
        "--devtools",
    };
    const auto ParsedDevToolsOrder = plana::cli::ParseArgs(HeadlessBeforeDevTools);
    REQUIRE(ParsedDevToolsOrder.Ok);
    REQUIRE(ParsedDevToolsOrder.Options.LaunchDevTools);
    REQUIRE(ParsedDevToolsOrder.Options.Mode == plana::runtime::RuntimeMode::Headless);
    REQUIRE(!ParsedDevToolsOrder.Options.Maximized);
    REQUIRE(ParsedDevToolsOrder.Options.DemoScene == plana::render::DemoSceneKind::RotatingCube);
    REQUIRE(ParsedDevToolsOrder.Options.SceneFilePath.empty());

    // --devtools defaults to maximized Window mode unless explicit window dimensions are passed
    const std::array<std::string_view, 1> DevToolsDefaultArgs = {"--devtools"};
    const auto ParsedDevToolsDefault = plana::cli::ParseArgs(DevToolsDefaultArgs);
    REQUIRE(ParsedDevToolsDefault.Ok);
    REQUIRE(ParsedDevToolsDefault.Options.LaunchDevTools);
    REQUIRE(ParsedDevToolsDefault.Options.Mode == plana::runtime::RuntimeMode::Window);
    REQUIRE(ParsedDevToolsDefault.Options.Maximized);
    // --devtools without --scene opens an empty world (scenes are picked from "Scene > Load Scene")
    REQUIRE(ParsedDevToolsDefault.Options.DemoScene == plana::render::DemoSceneKind::WorldScene);
    REQUIRE(ParsedDevToolsDefault.Options.StartEmptyWorldScene);
    REQUIRE(ParsedDevToolsDefault.Options.SceneFilePath.empty());

    const std::array<std::string_view, 3> DevToolsSceneArgs = {"--devtools", "--scene", "sandbox"};
    const auto ParsedDevToolsScene = plana::cli::ParseArgs(DevToolsSceneArgs);
    REQUIRE(ParsedDevToolsScene.Ok);
    REQUIRE(!ParsedDevToolsScene.Options.StartEmptyWorldScene);
    REQUIRE(ParsedDevToolsScene.Options.SceneFilePath == "engine://scenes/default_sandbox.scene.json");

    const std::array<std::string_view, 5> DevToolsSizedArgs = {
        "--devtools",
        "--width",
        "1280",
        "--height",
        "720",
    };
    const auto ParsedDevToolsSized = plana::cli::ParseArgs(DevToolsSizedArgs);
    REQUIRE(ParsedDevToolsSized.Ok);
    REQUIRE(ParsedDevToolsSized.Options.LaunchDevTools);
    REQUIRE(!ParsedDevToolsSized.Options.Maximized);

    const std::array<std::string_view, 2> WindowMaximizedArgs = {"--window", "--maximized"};
    const auto ParsedWindowMax = plana::cli::ParseArgs(WindowMaximizedArgs);
    REQUIRE(ParsedWindowMax.Ok);
    REQUIRE(ParsedWindowMax.Options.Mode == plana::runtime::RuntimeMode::Window);
    REQUIRE(ParsedWindowMax.Options.Maximized);

#if defined(PLANA_HEADLESS_ONLY)
    const std::array<std::string_view, 3> WindowArgs = {"--window", "--frames", "1"};
    REQUIRE(plana::cli::RunCli(WindowArgs) != 0);
#else
    plana::runtime::Runtime WindowedRuntime;
    plana::runtime::RuntimeConfig WinConfig{};
    WinConfig.Mode = plana::runtime::RuntimeMode::Window;
    WinConfig.Window.Title = "PlanaEngine Hidden Test";
    WinConfig.Window.Width = 640;
    WinConfig.Window.Height = 360;
    WinConfig.Window.Hidden = true;
    WinConfig.WorkerThreads = 2;
    WinConfig.MaxFrames = 3;

    if (WindowedRuntime.Initialize(WinConfig)) {
        REQUIRE(WindowedRuntime.GetPlatform().GetNativeWindowHandle() != nullptr);
        const auto WinStats = WindowedRuntime.Run();
        REQUIRE(WinStats.FramesExecuted == 3);
        const auto Snapshot = WindowedRuntime.Inspect();
        REQUIRE(Snapshot["mode"] == "Window");
        REQUIRE(Snapshot["platform"]["window_build_supported"] == true);
        WindowedRuntime.Shutdown();
    }
#endif

    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

// Runs a headless runtime for six frames whose first frame stalls in PrePhysics, mimicking startup
// costs (shader compilation, first uploads) that benchmarks must not fold into steady-state timings.
plana::runtime::RuntimeStats RunWithStalledFirstFrame(plana::u64 WarmupFrames, nlohmann::json& OutSnapshot) {
    using plana::runtime::FrameStage;
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 1;
    Config.MaxFrames = 6;
    Config.TimingWarmupFrames = WarmupFrames;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    EngineRuntime.RegisterStageCallback(
        FrameStage::PrePhysics,
        [](const plana::runtime::FrameContext& Context, plana::core::JobSystem&, plana::core::LinearAllocator&) {
            if (Context.FrameIndex == 0) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
        }
    );

    const plana::runtime::RuntimeStats Stats = EngineRuntime.Run();
    OutSnapshot = EngineRuntime.Inspect();
    EngineRuntime.Shutdown();
    return Stats;
}

}  // namespace

TEST_CASE("Runtime excludes timing warm-up frames from wall-clock and CPU stage aggregates", "[runtime][perf]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    constexpr double StallMs = 40.0;
    constexpr auto PrePhysicsIndex = static_cast<plana::usize>(plana::runtime::FrameStage::PrePhysics);

    SECTION("Without warm-up the stalled first frame dominates the aggregates") {
        nlohmann::json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(0, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Stats.TimedFrames == 6);
        REQUIRE(Stats.MaxFrameTimeMs >= StallMs);
        REQUIRE(Stats.StageTimings[PrePhysicsIndex].MaxMs >= StallMs);
        REQUIRE(Snapshot["stats"]["timing_warmup_frames"] == 0);
        REQUIRE(Snapshot["stats"]["timed_frames"] == 6);
    }

    SECTION("One warm-up frame removes the stall while every frame still executes") {
        nlohmann::json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(1, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Stats.SimTicksExecuted == 6);
        REQUIRE(Stats.TimedFrames == 5);
        REQUIRE(Stats.MaxFrameTimeMs < StallMs);
        REQUIRE(Stats.AverageFrameTimeMs == Catch::Approx(Stats.TotalWallTimeMs / 5.0));

        const plana::runtime::StageTimingStats& PrePhysics = Stats.StageTimings[PrePhysicsIndex];
        REQUIRE(PrePhysics.MaxMs < StallMs);
        REQUIRE(PrePhysics.AverageMs == Catch::Approx(PrePhysics.TotalMs / 5.0));

        REQUIRE(Snapshot["stats"]["frames_executed"] == 6);
        REQUIRE(Snapshot["stats"]["timing_warmup_frames"] == 1);
        REQUIRE(Snapshot["stats"]["timed_frames"] == 5);
        REQUIRE(Snapshot["stats"]["max_frame_time_ms"].get<double>() < StallMs);
    }

    SECTION("Warm-up covering the whole run leaves the aggregates empty but keeps the last frame") {
        nlohmann::json Snapshot;
        const plana::runtime::RuntimeStats Stats = RunWithStalledFirstFrame(10, Snapshot);
        REQUIRE(Stats.FramesExecuted == 6);
        REQUIRE(Stats.TimedFrames == 0);
        REQUIRE(Stats.TotalWallTimeMs == 0.0);
        REQUIRE(Stats.AverageFrameTimeMs == 0.0);
        REQUIRE(Stats.MaxFrameTimeMs == 0.0);
        REQUIRE(Stats.LastFrameTimeMs > 0.0);
        REQUIRE(Stats.StageTimings[PrePhysicsIndex].TotalMs == 0.0);
    }

    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Runtime counts long frames and perf.snapshot can skip the GPU wait", "[runtime][perf][agent]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.WorkerThreads = 1;
    Config.MaxFrames = 6;
    Config.DeterministicClock = true;
    REQUIRE(EngineRuntime.Initialize(Config));
    // 1.5 fixed ticks: 25 ms at the default 60 Hz.
    REQUIRE(EngineRuntime.GetLongFrameThresholdMs() == Catch::Approx(25.0));

    // Frames 1 and 3 stall past the threshold; the others run in well under a millisecond headless.
    EngineRuntime.RegisterStageCallback(
        plana::runtime::FrameStage::PrePhysics,
        [](const plana::runtime::FrameContext& Context, plana::core::JobSystem&, plana::core::LinearAllocator&) {
            if (Context.FrameIndex == 1 || Context.FrameIndex == 3) {
                std::this_thread::sleep_for(std::chrono::milliseconds(40));
            }
        }
    );
    const plana::runtime::RuntimeStats Stats = EngineRuntime.Run();
    REQUIRE(Stats.LongFrames >= 2);
    REQUIRE(Stats.LongFrames <= Stats.TimedFrames);

    plana::agent::AgentDispatcher Dispatcher(EngineRuntime);
    const nlohmann::json Performance = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "perf.snapshot"},
        {"params", {{"gpu", false}, {"reset_peaks", true}}},
    });
    REQUIRE(Performance.contains("result"));
    const nlohmann::json& Result = Performance["result"];
    REQUIRE(Result["frame_wall_time_ms"]["long_frames"] == Stats.LongFrames);
    REQUIRE(Result["frame_wall_time_ms"]["long_frame_threshold_ms"].get<double>() == Catch::Approx(25.0));
    REQUIRE(Result["gpu"]["skipped"] == true);
    REQUIRE(Result["audio_output"].contains("underrun_frames"));

    // reset_peaks resets the max, never the long-frame counter (recorders take deltas).
    REQUIRE(EngineRuntime.GetStats().LongFrames == Stats.LongFrames);
    REQUIRE(EngineRuntime.Inspect()["stats"]["long_frames"] == Stats.LongFrames);

    const nlohmann::json BadGpu = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "perf.snapshot"},
        {"params", {{"gpu", "no"}}},
    });
    REQUIRE(BadGpu.contains("error"));

    const nlohmann::json Audio = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "subsystem.inspect"},
        {"params", {{"subsystem", "audio"}}},
    });
    REQUIRE(Audio.contains("result"));
    REQUIRE(Audio["result"]["subsystem"] == "plana::audio::AudioEngine");
    REQUIRE(Audio["result"]["output_ring"].contains("underrun_frames"));

    EngineRuntime.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("CLI --warmup-frames extends bounded runs and rejects invalid values", "[cli][perf]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    const std::array<std::string_view, 5> Args = {"--headless", "--frames", "4", "--warmup-frames", "2"};
    const auto Parsed = plana::cli::ParseArgs(Args);
    REQUIRE(Parsed.Ok);
    REQUIRE(Parsed.Options.Frames == 4);
    REQUIRE(Parsed.Options.WarmupFrames == 2);
    REQUIRE(plana::cli::RunCli(Args) == 0);

    const std::array<std::string_view, 3> DefaultArgs = {"--headless", "--frames", "4"};
    REQUIRE(plana::cli::ParseArgs(DefaultArgs).Options.WarmupFrames == 0);

    const std::array<std::string_view, 2> BadValue = {"--warmup-frames", "abc"};
    REQUIRE(!plana::cli::ParseArgs(BadValue).Ok);

    const std::array<std::string_view, 1> MissingValue = {"--warmup-frames"};
    REQUIRE(!plana::cli::ParseArgs(MissingValue).Ok);

    const std::array<std::string_view, 5> Overflow = {
        "--headless",
        "--frames",
        "18446744073709551615",
        "--warmup-frames",
        "1",
    };
    REQUIRE(!plana::cli::ParseArgs(Overflow).Ok);

    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

// Boots a headless runtime on a temp content root, writes a Tuning file, edits it on disk, and steps one frame.
// Returns how many Hot Reload events that frame applied.
[[nodiscard]] plana::u64 CountHotReloadsAfterEdit(std::optional<plana::u32> PollIntervalMs, const char* Stem) {
    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath(Stem);
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "config", Ec);

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    Config.HotReloadPollIntervalMs = PollIntervalMs;
    REQUIRE(Engine.Initialize(Config));

    std::string Error;
    REQUIRE(Engine.SaveTuning("engine://config/poll_tuning.json", Error));
    REQUIRE(Engine.LoadTuning("engine://config/poll_tuning.json", Error));
    REQUIRE(Engine.GetVfs().WriteTextAtomic(
        "engine://config/poll_tuning.json",
        R"({"schema_version":1,"engine":{"simulation_speed_scale":2.5}})"
    ));
    REQUIRE(Engine.StepFrame());
    const plana::u64 Applied = Engine.GetStats().HotReloadEventsApplied;

    Engine.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
    return Applied;
}

}  // namespace

TEST_CASE("Hot Reload poll interval is configurable and defaults to every frame headless", "[runtime][hotreload]") {
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    SECTION("Default headless polling applies an on-disk edit on the next frame") {
        REQUIRE(CountHotReloadsAfterEdit(std::nullopt, "plana_poll_default") == 1u);
    }
    SECTION("A long interval defers polling past the first frame") {
        REQUIRE(CountHotReloadsAfterEdit(3'600'000u, "plana_poll_deferred") == 0u);
    }

    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("CLI --no-hot-reload and --hot-reload-poll-ms map onto RuntimeConfig options", "[cli][hotreload]") {
    const std::array<std::string_view, 4> Args = {"--headless", "--no-hot-reload", "--hot-reload-poll-ms", "250"};
    const auto Parsed = plana::cli::ParseArgs(Args);
    REQUIRE(Parsed.Ok);
    REQUIRE_FALSE(Parsed.Options.EnableHotReload);
    REQUIRE(Parsed.Options.HotReloadPollIntervalMs == std::optional<plana::u32>{250u});

    const std::array<std::string_view, 1> DefaultArgs = {"--headless"};
    const auto Defaults = plana::cli::ParseArgs(DefaultArgs);
    REQUIRE(Defaults.Options.EnableHotReload);
    REQUIRE_FALSE(Defaults.Options.HotReloadPollIntervalMs.has_value());

    const std::array<std::string_view, 2> BadValue = {"--hot-reload-poll-ms", "-5"};
    REQUIRE_FALSE(plana::cli::ParseArgs(BadValue).Ok);
    const std::array<std::string_view, 1> MissingValue = {"--hot-reload-poll-ms"};
    REQUIRE_FALSE(plana::cli::ParseArgs(MissingValue).Ok);
}
