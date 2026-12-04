#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "TestGpu.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// Particle emitters (world::ParticleEmitterComponent) and their simulation (world::ParticleSimulation): emission,
// lifetime, determinism, detached pools; the sample games' muzzle flash, impact debris and landing dust; and the
// particle pass drawing them (frames saved for review when PLANA_TEST_IMAGE_DIR is set).

namespace {

using namespace plana;

constexpr f32 TickSec = 1.0f / 60.0f;

[[nodiscard]] world::EntityId AddEmitter(world::World& SimWorld, const world::ParticleEmitterComponent& Emitter) {
    const world::EntityId Entity = SimWorld.CreateEntity("Emitter");
    SimWorld.AddOrReplace<world::TransformComponent>(Entity, world::TransformComponent{});
    SimWorld.AddOrReplace<world::ParticleEmitterComponent>(Entity, Emitter);
    return Entity;
}

void StepTicks(world::ParticleSimulation& Simulation, world::World& SimWorld, u64& Tick, int Count) {
    for (int Index = 0; Index < Count; ++Index) {
        Simulation.Step(SimWorld, TickSec, Tick++);
    }
}

[[nodiscard]] std::vector<world::Particle> AllParticles(const world::ParticleSimulation& Simulation) {
    std::vector<world::Particle> Result;
    for (const auto& [Emitter, Pool] : Simulation.GetPools()) {
        Result.insert(Result.end(), Pool.Particles.begin(), Pool.Particles.end());
    }
    return Result;
}

[[nodiscard]] world::ParticleEmitterComponent BurstOnlyEmitter() {
    world::ParticleEmitterComponent Emitter{};
    Emitter.BurstCount = 12;
    Emitter.LifetimeSec = 0.5f;
    Emitter.LifetimeVariationRatio = 0.0f;
    Emitter.SpeedMps = 4.0f;
    Emitter.SpeedVariationRatio = 0.0f;
    return Emitter;
}

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE("Particles: continuous emission follows the rate and particles die at their lifetime", "[particles][world]") {
    world::World SimWorld;
    world::ParticleEmitterComponent Emitter{};
    Emitter.SpawnRatePerSec = 30.0f;
    Emitter.LifetimeSec = 10.0f;
    Emitter.LifetimeVariationRatio = 0.0f;
    const world::EntityId Entity = AddEmitter(SimWorld, Emitter);

    world::ParticleSimulation Simulation;
    u64 Tick = 0;
    StepTicks(Simulation, SimWorld, Tick, 60);
    CHECK(Simulation.GetLiveParticleCount() == 30u);
    CHECK(SimWorld.TryGet<world::ParticleEmitterComponent>(Entity)->LiveParticles == 30u);

    // Bursts only from here on: the live particles age out after their lifetime.
    auto* Live = SimWorld.TryGet<world::ParticleEmitterComponent>(Entity);
    Live->SpawnRatePerSec = 0.0f;
    Live->LifetimeSec = 0.5f;
    world::ParticleSimulation ShortLived;
    Tick = 0;
    ShortLived.RequestBurst(world::ParticleBurstRequest{.Emitter = SimWorld.GetUuid(Entity), .Count = 8});
    StepTicks(ShortLived, SimWorld, Tick, 1);
    CHECK(ShortLived.GetLiveParticleCount() == 8u);
    StepTicks(ShortLived, SimWorld, Tick, 24);  // 0.4 s old
    CHECK(ShortLived.GetLiveParticleCount() == 8u);
    StepTicks(ShortLived, SimWorld, Tick, 12);  // 0.6 s old
    CHECK(ShortLived.GetLiveParticleCount() == 0u);
    CHECK(SimWorld.TryGet<world::ParticleEmitterComponent>(Entity)->LiveParticles == 0u);
}

TEST_CASE("Particles: a placed burst starts at its position and flies along its direction", "[particles][world]") {
    world::World SimWorld;
    world::ParticleEmitterComponent Emitter = BurstOnlyEmitter();
    Emitter.ConeAngleDeg = core::Degrees{0.0f};
    Emitter.AccelerationMps2 = core::Vec3{0.0f, -9.81f, 0.0f};
    const world::EntityId Entity = AddEmitter(SimWorld, Emitter);
    const world::EntityRef EmitterRef{.Id = SimWorld.GetUuid(Entity), .Entity = Entity};

    world::ParticleSimulation Simulation;
    gameplay::GameParticles Particles(Simulation);
    Particles.BurstAt(EmitterRef, core::WorldPosition64{10.0, 2.0, -3.0}, core::Vec3{1.0f, 0.0f, 0.0f}, 5);
    u64 Tick = 0;
    StepTicks(Simulation, SimWorld, Tick, 1);
    std::vector<world::Particle> Spawned = AllParticles(Simulation);
    REQUIRE(Spawned.size() == 5u);
    for (const world::Particle& Value : Spawned) {
        CHECK(Value.Position.X == Catch::Approx(10.0));
        CHECK(Value.Position.Y == Catch::Approx(2.0));
        CHECK(Value.VelocityMps.x == Catch::Approx(4.0f));
    }

    StepTicks(Simulation, SimWorld, Tick, 6);
    for (const world::Particle& Value : AllParticles(Simulation)) {
        CHECK(Value.Position.X > 10.3);
        CHECK(Value.Position.Y < 2.0);  // gravity
        CHECK(Value.Position.Z == Catch::Approx(-3.0).margin(1e-4));
    }

    // An unplaced burst starts at the emitter entity; an unknown emitter is dropped.
    Particles.Burst(EmitterRef);
    Particles.Burst(world::EntityRef{.Id = core::Uuid{7u, 7u}});
    StepTicks(Simulation, SimWorld, Tick, 1);
    CHECK(Simulation.GetLiveParticleCount() == 5u + Emitter.BurstCount);
}

TEST_CASE("Particles: spawning is deterministic per world seed", "[particles][world][determinism]") {
    const auto Run = [](u64 Seed) {
        world::World SimWorld(Seed);
        world::ParticleEmitterComponent Emitter = BurstOnlyEmitter();
        Emitter.ConeAngleDeg = core::Degrees{60.0f};
        Emitter.SpeedVariationRatio = 0.5f;
        Emitter.SpawnRadiusM = 0.2f;
        Emitter.SpawnRatePerSec = 45.0f;
        const world::EntityId Entity = AddEmitter(SimWorld, Emitter);
        world::ParticleSimulation Simulation;
        Simulation.RequestBurst(world::ParticleBurstRequest{.Emitter = SimWorld.GetUuid(Entity)});
        u64 Tick = 0;
        StepTicks(Simulation, SimWorld, Tick, 10);
        return AllParticles(Simulation);
    };
    const std::vector<world::Particle> First = Run(11u);
    const std::vector<world::Particle> Again = Run(11u);
    const std::vector<world::Particle> OtherSeed = Run(12u);
    REQUIRE(First.size() == Again.size());
    REQUIRE(First.size() == OtherSeed.size());
    REQUIRE_FALSE(First.empty());
    bool AnyDifferent = false;
    for (usize Index = 0; Index < First.size(); ++Index) {
        CHECK(First[Index].Position.X == Again[Index].Position.X);
        CHECK(First[Index].Position.Y == Again[Index].Position.Y);
        CHECK(First[Index].Position.Z == Again[Index].Position.Z);
        CHECK(First[Index].LifetimeSec == Again[Index].LifetimeSec);
        AnyDifferent = AnyDifferent || (First[Index].Position.X != OtherSeed[Index].Position.X);
    }
    CHECK(AnyDifferent);
}

TEST_CASE("Particles: limits, pauses and destroyed emitters", "[particles][world]") {
    world::World SimWorld;
    world::ParticleEmitterComponent Emitter = BurstOnlyEmitter();
    Emitter.MaxParticles = 20;
    const world::EntityId Entity = AddEmitter(SimWorld, Emitter);
    const core::Uuid Id = SimWorld.GetUuid(Entity);

    world::ParticleSimulation Simulation;
    u64 Tick = 0;
    // MaxParticles caps the pool: 12 + 12 requested, 20 kept.
    Simulation.RequestBurst(world::ParticleBurstRequest{.Emitter = Id});
    Simulation.RequestBurst(world::ParticleBurstRequest{.Emitter = Id});
    StepTicks(Simulation, SimWorld, Tick, 1);
    CHECK(Simulation.GetLiveParticleCount() == 20u);

    // A paused step (no time) changes nothing and keeps the request for the next step.
    const std::vector<world::Particle> BeforePause = AllParticles(Simulation);
    Simulation.RequestBurst(world::ParticleBurstRequest{.Emitter = Id, .Count = 1});
    Simulation.Step(SimWorld, 0.0f, Tick);
    const std::vector<world::Particle> AfterPause = AllParticles(Simulation);
    REQUIRE(AfterPause.size() == BeforePause.size());
    CHECK(AfterPause.front().AgeSec == BeforePause.front().AgeSec);
    CHECK(Simulation.Inspect()["pending_bursts"].get<usize>() == 1u);

    // Destroying the emitter detaches its pool: the particles fly on until their lifetime ends, then the pool goes.
    REQUIRE(SimWorld.DestroyEntity(Entity));
    StepTicks(Simulation, SimWorld, Tick, 1);
    REQUIRE(Simulation.GetPools().size() == 1u);
    CHECK(Simulation.GetPools().begin()->second.Detached);
    CHECK(Simulation.GetLiveParticleCount() == 20u);
    StepTicks(Simulation, SimWorld, Tick, 40);
    CHECK(Simulation.GetPools().empty());

    // Color and size run linearly from start to end over the lifetime.
    world::Particle Halfway{};
    Halfway.AgeSec = 0.25f;
    Halfway.LifetimeSec = 0.5f;
    Emitter.StartSizeM = 0.1f;
    Emitter.EndSizeM = 0.3f;
    Emitter.StartColor = core::Vec4{1.0f, 0.0f, 0.0f, 1.0f};
    Emitter.EndColor = core::Vec4{0.0f, 0.0f, 1.0f, 0.0f};
    CHECK(world::EvaluateParticleSizeM(Emitter, Halfway) == Catch::Approx(0.2f));
    const core::Vec4 Color = world::EvaluateParticleColor(Emitter, Halfway);
    CHECK(Color.x == Catch::Approx(0.5f));
    CHECK(Color.z == Catch::Approx(0.5f));
    CHECK(Color.w == Catch::Approx(0.5f));
}

namespace {

// A sample game session driven like an agent (sim.step with named inputs), optionally rendering.
template <typename ModuleType>
class ParticleSampleSession {
public:
    ParticleSampleSession(const char* ScenePath, bool WithGraphics) {
        PreviousConsole = core::Logger::IsConsoleEnabled();
        core::Logger::SetConsoleEnabled(false);
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-particles";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = WithGraphics ? runtime::GraphicsMode::Enabled : runtime::GraphicsMode::Disabled;
        Config.EnableGpuValidation = WithGraphics;
        Config.DemoScene = render::DemoSceneKind::WorldScene;
        Config.ContentRootDirectory = GetContentDirectory().string();
        Config.InitialScenePath = ScenePath;
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;
        Config.GameModule = &Module;
        Config.Window.Width = 640;
        Config.Window.Height = 360;
        Initialized = Engine.Initialize(Config);
        if (Initialized) {
            Dispatcher.emplace(Engine);
        }
    }
    ~ParticleSampleSession() {
        Dispatcher.reset();
        Engine.Shutdown();
        core::Logger::SetConsoleEnabled(PreviousConsole);
    }
    ParticleSampleSession(const ParticleSampleSession&) = delete;
    ParticleSampleSession& operator=(const ParticleSampleSession&) = delete;

    nlohmann::json Step(int Frames, nlohmann::json Inputs = nlohmann::json::array()) {
        nlohmann::json Params = {{"frames", Frames}};
        if (!Inputs.empty()) {
            Params["inputs"] = std::move(Inputs);
        }
        if (!Dispatcher.has_value()) {
            return nlohmann::json::object();
        }
        return Dispatcher->ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "sim.step"},
            {"params", std::move(Params)},
        });
    }

    [[nodiscard]] u32 LiveParticlesOf(const char* EmitterName) {
        const world::EntityId Entity = Engine.GetWorld().FindEntityByName(EmitterName);
        const auto* Emitter = Engine.GetWorld().TryGet<world::ParticleEmitterComponent>(Entity);
        return Emitter != nullptr ? Emitter->LiveParticles : 0u;
    }

    void SetAllEmittersEnabled(bool Enabled) {
        Engine.GetWorld().EachDeterministic<world::ParticleEmitterComponent>(
            [Enabled](world::EntityId, world::ParticleEmitterComponent& Emitter) {
                Emitter.Enabled = Enabled;
            }
        );
    }

    ModuleType Module;
    runtime::Runtime Engine;
    bool Initialized = false;

private:
    bool PreviousConsole = false;
    std::optional<agent::AgentDispatcher> Dispatcher;
};

[[nodiscard]] nlohmann::json OneAction(const char* Action) {
    return nlohmann::json::array({nlohmann::json{{"actions", {Action}}}});
}

constexpr const char* FirstPersonScene = "game://scenes/first_person_sample.scene.json";
constexpr const char* ThirdPersonScene = "game://scenes/third_person_sample.scene.json";

}  // namespace

TEST_CASE(
    "Particles: the first-person sample bursts a muzzle flash and impact debris",
    "[particles][game_project][first_person_sample]"
) {
    ParticleSampleSession<games::first_person_sample::FirstPersonSampleModule> Session(FirstPersonScene, false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Step(30).contains("result"));
    CHECK(Session.LiveParticlesOf("MuzzleFlash") == 0u);

    REQUIRE(Session.Step(1, OneAction("primary_action")).contains("result"));
    CHECK(Session.LiveParticlesOf("MuzzleFlash") == 10u);
    CHECK(Session.LiveParticlesOf("ImpactDebris") == 0u);

    // The ball reaches the block wall 10 m ahead within half a second and throws up debris.
    u32 MostDebris = 0;
    for (int Frame = 0; Frame < 30; ++Frame) {
        REQUIRE(Session.Step(1).contains("result"));
        MostDebris = std::max(MostDebris, Session.LiveParticlesOf("ImpactDebris"));
    }
    CHECK(Session.LiveParticlesOf("MuzzleFlash") == 0u);
    CHECK(MostDebris >= 16u);
    const nlohmann::json Inspect = Session.Engine.Inspect()["particles"];
    CHECK(Inspect["emitters"].size() >= 2u);
}

TEST_CASE(
    "Particles: the third-person sample kicks up dust on landing and sparkles over the goal",
    "[particles][game_project][third_person_sample]"
) {
    ParticleSampleSession<games::third_person_sample::ThirdPersonSampleModule> Session(ThirdPersonScene, false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Step(30).contains("result"));
    // The goal emits continuously (14 per second).
    CHECK(Session.LiveParticlesOf("GoalSparkles") > 0u);
    CHECK(Session.LiveParticlesOf("LandingDustEffect") == 0u);

    // One jump in place: the landing (about 1 s later) bursts the dust once.
    REQUIRE(Session.Step(1, OneAction("jump")).contains("result"));
    u32 MostDust = 0;
    for (int Frame = 0; Frame < 90; ++Frame) {
        REQUIRE(Session.Step(1).contains("result"));
        MostDust = std::max(MostDust, Session.LiveParticlesOf("LandingDustEffect"));
    }
    CHECK(MostDust == 18u);
    const world::EntityId Player = Session.Engine.GetWorld().FindEntityByName("PlayerMannequin");
    const auto* Dust = Session.Engine.GetWorld().TryGet<games::third_person_sample::LandingDustComponent>(Player);
    REQUIRE(Dust != nullptr);
    CHECK(Dust->Landings == 1u);
}

namespace {

// Mean absolute per-channel difference of two same-sized images (0..1).
[[nodiscard]] double MeanAbsoluteDifference(const render::ImageRgba8& Left, const render::ImageRgba8& Right) {
    if (Left.Pixels.size() != Right.Pixels.size() || Left.Pixels.empty()) {
        return 0.0;
    }
    double Sum = 0.0;
    for (usize Index = 0; Index < Left.Pixels.size(); ++Index) {
        if (Index % 4u == 3u) {
            continue;
        }
        Sum += std::abs(static_cast<double>(Left.Pixels[Index]) - static_cast<double>(Right.Pixels[Index]));
    }
    return Sum / (255.0 * static_cast<double>(Left.Pixels.size()) * 0.75);
}

struct CaptureStep {
    // Frames to step before this capture, with the inputs of those frames.
    int Frames = 0;
    nlohmann::json Inputs = nlohmann::json::array();
    std::string Name;
};

// Plays the same input script with particles on and off, capturing a frame after each step.
template <typename ModuleType>
[[nodiscard]] std::optional<std::vector<std::pair<render::ImageRgba8, render::ImageRgba8>>> CaptureWithAndWithout(
    const char* ScenePath,
    const std::vector<CaptureStep>& Script
) {
    std::vector<std::pair<render::ImageRgba8, render::ImageRgba8>> Frames(Script.size());
    for (const bool WithParticles : {true, false}) {
        ParticleSampleSession<ModuleType> Session(ScenePath, true);
        if (!Session.Initialized) {
            return std::nullopt;
        }
        Session.Engine.GetTuning().GetEngineParamsMutable().AutoExposureEnabled = false;
        Session.SetAllEmittersEnabled(WithParticles);
        for (usize Index = 0; Index < Script.size(); ++Index) {
            REQUIRE(Session.Step(Script[Index].Frames, Script[Index].Inputs).contains("result"));
            render::ImageRgba8& Target = WithParticles ? Frames[Index].first : Frames[Index].second;
            REQUIRE(Session.Engine.RenderAndCaptureOffscreen(Target, true));
        }
        const rhi::ValidationStats Validation = Session.Engine.GetRenderer()->GetDevice().GetValidationStats();
        CHECK(Validation.ErrorCount == 0u);
        if (WithParticles) {
            CHECK(Session.Engine.GetRenderer()->Inspect()["last_frame_stats"]["particles"].template get<u32>() > 0u);
        }
    }
    return Frames;
}

void SaveAndCompare(
    const std::vector<CaptureStep>& Script,
    const std::vector<std::pair<render::ImageRgba8, render::ImageRgba8>>& Frames,
    double& OutLargestDifference
) {
    OutLargestDifference = 0.0;
    for (usize Index = 0; Index < Script.size(); ++Index) {
        (void)test::SaveTestImage(std::format("particles_{}_after", Script[Index].Name), Frames[Index].first);
        (void)test::SaveTestImage(std::format("particles_{}_before", Script[Index].Name), Frames[Index].second);
        const double Difference = MeanAbsoluteDifference(Frames[Index].first, Frames[Index].second);
        INFO(Script[Index].Name << " mean difference " << Difference);
        OutLargestDifference = std::max(OutLargestDifference, Difference);
    }
}

}  // namespace

TEST_CASE("Particles: the particle pass draws the sample effects", "[particles][render][gpu]") {
    // First person: the shot (muzzle flash), then the ball hitting the wall (debris).
    const std::vector<CaptureStep> ShotScript = {
        {.Frames = 30, .Inputs = nlohmann::json::array(), .Name = "fps_ready"},
        {.Frames = 1, .Inputs = OneAction("primary_action"), .Name = "fps_muzzle_1"},
        {.Frames = 1, .Inputs = nlohmann::json::array(), .Name = "fps_muzzle_2"},
        {.Frames = 18, .Inputs = nlohmann::json::array(), .Name = "fps_impact_20"},
        {.Frames = 4, .Inputs = nlohmann::json::array(), .Name = "fps_impact_24"},
        {.Frames = 6, .Inputs = nlohmann::json::array(), .Name = "fps_impact_30"},
    };
    const auto ShotFrames =
        CaptureWithAndWithout<games::first_person_sample::FirstPersonSampleModule>(FirstPersonScene, ShotScript);
    if (!ShotFrames.has_value()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle render test");
        return;
    }
    double ShotDifference = 0.0;
    SaveAndCompare(ShotScript, *ShotFrames, ShotDifference);
    // Nothing is emitted before the shot; the flash and debris change the picture afterwards.
    CHECK(MeanAbsoluteDifference((*ShotFrames)[0].first, (*ShotFrames)[0].second) < 1e-3);
    CHECK(MeanAbsoluteDifference((*ShotFrames)[1].first, (*ShotFrames)[1].second) > 1e-4);
    CHECK(ShotDifference > 1e-4);

    // Third person: the goal sparkles, then the dust of one jump's landing.
    std::vector<CaptureStep> JumpScript = {
        {.Frames = 30, .Inputs = nlohmann::json::array(), .Name = "tps_ready"},
        {.Frames = 1, .Inputs = OneAction("jump"), .Name = "tps_jump"},
    };
    for (int Tick = 50; Tick <= 74; Tick += 4) {
        JumpScript.push_back(
            {.Frames = 4, .Inputs = nlohmann::json::array(), .Name = std::format("tps_land_{}", Tick)}
        );
    }
    JumpScript[2].Frames = 49;
    const auto JumpFrames =
        CaptureWithAndWithout<games::third_person_sample::ThirdPersonSampleModule>(ThirdPersonScene, JumpScript);
    if (!JumpFrames.has_value()) {
        FAIL("the third person sample did not initialize");
        return;
    }
    double JumpDifference = 0.0;
    SaveAndCompare(JumpScript, *JumpFrames, JumpDifference);
    CHECK(JumpDifference > 1e-4);
}
