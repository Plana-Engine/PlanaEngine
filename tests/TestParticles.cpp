#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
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
#include "plana/world/ParticleEffect.h"
#include "plana/world/ParticleSimulation.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// Particle effect files (world::ParticleEffectDescription: parsing, parameters, curves), their simulation
// (world::ParticleSimulation: effects on entities and played effects, lifetime, determinism, detaching, hot reload);
// the sample games' muzzle flash, impact debris and goal sparkles; and the particle pass drawing them (frames saved for
// review when PLANA_TEST_IMAGE_DIR is set).

namespace {

using namespace plana;

constexpr f32 TickSec = 1.0f / 60.0f;
constexpr const char* TestEffectPath = "engine://particles/test.particle.json";

// One emitter with the given spawn, init, update and render JSON (render defaults to an unlit sprite).
[[nodiscard]] nlohmann::json OneEmitterEffect(
    nlohmann::json Spawn,
    nlohmann::json Init,
    nlohmann::json Update = nlohmann::json::array(),
    nlohmann::json Render = {{"type", "Sprite"}}
) {
    return nlohmann::json{
        {"schema_version", 1},
        {"emitters",
         nlohmann::json::array({nlohmann::json{
             {"name", "main"},
             {"spawn", std::move(Spawn)},
             {"init", std::move(Init)},
             {"update", std::move(Update)},
             {"render", std::move(Render)},
         }})},
    };
}

void LoadEffect(
    world::ParticleSimulation& Simulation,
    const nlohmann::json& Effect,
    const char* Path = TestEffectPath
) {
    std::string Error;
    REQUIRE(Simulation.GetEffects().LoadFromJson(Path, Effect, Error));
    CHECK(Error.empty());
}

[[nodiscard]] world::EntityId AddEffectEntity(world::World& SimWorld, const char* Path = TestEffectPath) {
    const world::EntityId Entity = SimWorld.CreateEntity("Effect");
    SimWorld.AddOrReplace<world::TransformComponent>(Entity, world::TransformComponent{});
    world::ParticleEffectComponent Component{};
    Component.EffectPath = Path;
    SimWorld.AddOrReplace<world::ParticleEffectComponent>(Entity, Component);
    return Entity;
}

void StepTicks(world::ParticleSimulation& Simulation, world::World& SimWorld, u64& Tick, int Count) {
    for (int Index = 0; Index < Count; ++Index) {
        Simulation.Step(SimWorld, TickSec, Tick++);
    }
}

[[nodiscard]] std::vector<world::Particle> AllParticles(const world::ParticleSimulation& Simulation) {
    std::vector<world::Particle> Result;
    const auto Append = [&Result](const world::ParticleEffectInstance& Instance) {
        for (const world::ParticleEmitterPool& Pool : Instance.Pools) {
            Result.insert(Result.end(), Pool.Particles.begin(), Pool.Particles.end());
        }
    };
    for (const auto& [Id, Instance] : Simulation.GetEntityInstances()) {
        Append(Instance);
    }
    for (const world::ParticleEffectInstance& Instance : Simulation.GetPlayedInstances()) {
        Append(Instance);
    }
    return Result;
}

// 12 particles per burst flying 4 m/s straight along +Z for 0.5 s.
[[nodiscard]] nlohmann::json BurstOnlyEffect() {
    return OneEmitterEffect(
        {{"burst_count", 12}},
        nlohmann::json::array({
            {{"type", "Lifetime"}, {"sec", 0.5}},
            {{"type", "ConeVelocity"}, {"angle_deg", 0.0}, {"speed_mps", 4.0}},
        })
    );
}

[[nodiscard]] std::string ParseError(const nlohmann::json& Effect) {
    world::ParticleEffectDescription Parsed{};
    std::string Error;
    CHECK_FALSE(world::ParseParticleEffect(Effect, TestEffectPath, Parsed, Error));
    return Error;
}

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE("Particles: an effect file folds its modules into emitters", "[particles][world]") {
    const nlohmann::json Effect = {
        {"schema_version", 1},
        {"parameters", {{"tint", {1.0, 0.5, 0.25, 1.0}}, {"speed", 3.0}}},
        {"emitters",
         nlohmann::json::array({
             {
                 {"name", "flash"},
                 {"max_particles", 32},
                 {"spawn", {{"burst_count", 6}, {"rate_per_sec", 10.0}, {"duration_sec", 0.5}}},
                 {"init",
                  nlohmann::json::array({
                      {{"type", "Lifetime"}, {"sec", {{"random", {0.1, 0.3}}}}},
                      {{"type", "SpawnSphere"}, {"radius_m", 0.2}},
                      {{"type", "ConeVelocity"}, {"angle_deg", 20.0}, {"speed_mps", {{"parameter", "speed"}}}},
                      {{"type", "Size"}, {"m", 0.12}},
                      {{"type", "Color"}, {"color", {{"parameter", "tint"}}}},
                  })},
                 {"update",
                  nlohmann::json::array({
                      {{"type", "Acceleration"}, {"mps2", {0.0, -9.81, 0.0}}},
                      {{"type", "Drag"}, {"per_sec", 2.0}},
                      {{"type", "SizeOverLife"}, {"scale", {{"over_life", {{0.0, 1.0}, {1.0, 0.0}}}}}},
                      {{"type", "ColorOverLife"},
                       {"color", {{"gradient", {{0.0, {1.0, 1.0, 1.0, 1.0}}, {1.0, {1.0, 1.0, 1.0, 0.0}}}}}}},
                  })},
                 {"render",
                  {{"type", "Sprite"},
                   {"blend_mode", "Additive"},
                   {"lighting", "Lit"},
                   {"emissive_nits", 5000.0},
                   {"sort_priority", 2}}},
             },
             {{"name", "smoke"}, {"render", {{"type", "Sprite"}}}},
         })},
    };
    world::ParticleEffectDescription Parsed{};
    std::string Error;
    REQUIRE(world::ParseParticleEffect(Effect, TestEffectPath, Parsed, Error));
    REQUIRE(Parsed.Emitters.size() == 2u);

    const std::vector<world::ParticleEmitterDescription> Defaults = Parsed.ResolveEmitters({});
    const world::ParticleEmitterDescription& Flash = Defaults[0];
    CHECK(Flash.Name == "flash");
    CHECK(Flash.MaxParticles == 32u);
    CHECK(Flash.BurstCount == 6u);
    CHECK(Flash.SpawnRatePerSec == Catch::Approx(10.0f));
    CHECK(Flash.DurationSec == Catch::Approx(0.5f));
    CHECK(Flash.LifetimeSec.Min == Catch::Approx(0.1f));
    CHECK(Flash.LifetimeSec.Max == Catch::Approx(0.3f));
    CHECK(Flash.SpawnSphereRadiusM == Catch::Approx(0.2f));
    CHECK(Flash.ConeAngleDeg.Value == Catch::Approx(20.0f));
    CHECK(Flash.SpeedMps.Min == Catch::Approx(3.0f));
    CHECK(Flash.Color.Min.y == Catch::Approx(0.5f));
    CHECK(Flash.AccelerationMps2.y == Catch::Approx(-9.81f));
    CHECK(Flash.DragPerSec == Catch::Approx(2.0f));
    CHECK(Flash.BlendMode == world::ParticleBlendMode::Additive);
    CHECK(Flash.Lighting == world::ParticleLighting::Lit);
    CHECK(Flash.EmissiveNits == Catch::Approx(5000.0f));
    CHECK(Flash.SortPriority == 2);
    // Curves are linear between keys and flat outside them.
    CHECK(Flash.SizeOverLife.Evaluate(0.25f) == Catch::Approx(0.75f));
    CHECK(Flash.ColorOverLife.Evaluate(0.5f).w == Catch::Approx(0.5f));
    CHECK(Flash.ColorOverLife.Evaluate(2.0f).w == Catch::Approx(0.0f));
    // An emitter that lists no modules gets the defaults.
    CHECK(Defaults[1].BurstCount == 0u);
    CHECK(Defaults[1].SizeOverLife.Evaluate(0.5f) == Catch::Approx(1.0f));

    // Overrides replace parameters of the same kind; others are reported.
    const std::vector<world::ParticleParameterOverride> Overrides = {
        {.Name = "speed", .Value = {.Value = core::Vec4{8.0f, 0.0f, 0.0f, 0.0f}, .Size = 1u}},
        {.Name = "missing", .Value = {.Value = core::Vec4{1.0f, 0.0f, 0.0f, 0.0f}, .Size = 1u}},
        {.Name = "tint", .Value = {.Value = core::Vec4{0.0f, 1.0f, 0.0f, 1.0f}, .Size = 4u}},
    };
    std::vector<std::string> Unknown;
    const std::vector<world::ParticleEmitterDescription> Overridden = Parsed.ResolveEmitters(Overrides, &Unknown);
    CHECK(Overridden[0].SpeedMps.Max == Catch::Approx(8.0f));
    CHECK(Overridden[0].Color.Min.x == Catch::Approx(0.0f));
    CHECK(Unknown == std::vector<std::string>{"missing"});
}

TEST_CASE("Particles: a wrong effect file names the place of its first problem", "[particles][world]") {
    const auto WithStartModule = [](nlohmann::json Init) {
        return OneEmitterEffect(nlohmann::json::object(), nlohmann::json::array({std::move(Init)}));
    };
    CHECK(ParseError(WithStartModule({{"type", "Spin"}}))
              .starts_with("emitters[0].init[0].type: unknown init module 'Spin'"));
    CHECK(ParseError(WithStartModule({{"type", "Size"}, {"m", 0.1}, {"color", 1.0}}))
              .starts_with("emitters[0].init[0].color"));
    CHECK(ParseError(WithStartModule({{"type", "Size"}})).find("missing \"m\"") != std::string::npos);
    CHECK(
        ParseError(WithStartModule({{"type", "Size"}, {"m", {{"random", {0.3, 0.1}}}}})).find("larger") !=
        std::string::npos
    );
    CHECK(
        ParseError(
            WithStartModule({{"type", "Color"}, {"color", {{"parameter", "nope"}}}})
        ).find("no parameter 'nope'") != std::string::npos
    );
    CHECK(
        ParseError(
            OneEmitterEffect(
                nlohmann::json::object(),
                nlohmann::json::array(),
                nlohmann::json::array(
                    {{{"type", "SizeOverLife"}, {"scale", {{"over_life", {{0.5, 1.0}, {0.2, 0.0}}}}}}}
                )
            )
        ).find("rise") != std::string::npos
    );
    CHECK(ParseError(OneEmitterEffect(
                         nlohmann::json::object(),
                         nlohmann::json::array(),
                         nlohmann::json::array(),
                         {{"type", "Ribbon"}}
                     ))
              .starts_with("emitters[0].render.type"));
    nlohmann::json Twice = WithStartModule({{"type", "Size"}, {"m", 0.1}});
    Twice["emitters"][0]["init"].push_back({{"type", "Size"}, {"m", 0.2}});
    CHECK(ParseError(Twice).find("listed twice") != std::string::npos);
    nlohmann::json OldVersion = BurstOnlyEffect();
    OldVersion["schema_version"] = 0;
    CHECK(ParseError(OldVersion).starts_with("schema_version"));
    nlohmann::json SameNames = BurstOnlyEffect();
    SameNames["emitters"].push_back(SameNames["emitters"][0]);
    CHECK(ParseError(SameNames).find("share this name") != std::string::npos);
    nlohmann::json ColorAsNumber = BurstOnlyEffect();
    ColorAsNumber["parameters"] = {{"tint", 1.0}};
    ColorAsNumber["emitters"][0]["init"].push_back({{"type", "Color"}, {"color", {{"parameter", "tint"}}}});
    CHECK(ParseError(ColorAsNumber).find("is a number, expected a color") != std::string::npos);
}

TEST_CASE("Particles: continuous emission follows the rate and particles die at their lifetime", "[particles][world]") {
    world::World SimWorld;
    world::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect({{"rate_per_sec", 30.0}}, nlohmann::json::array({{{"type", "Lifetime"}, {"sec", 10.0}}}))
    );
    const world::EntityId Entity = AddEffectEntity(SimWorld);
    u64 Tick = 0;
    StepTicks(Simulation, SimWorld, Tick, 60);
    CHECK(Simulation.GetLiveParticleCount() == 30u);
    CHECK(SimWorld.TryGet<world::ParticleEffectComponent>(Entity)->LiveParticles == 30u);

    // Bursts only from here on: the live particles age out after their lifetime.
    world::ParticleSimulation ShortLived;
    LoadEffect(ShortLived, BurstOnlyEffect());
    Tick = 0;
    ShortLived.RequestBurst(SimWorld.GetUuid(Entity));
    StepTicks(ShortLived, SimWorld, Tick, 1);
    CHECK(ShortLived.GetLiveParticleCount() == 12u);
    StepTicks(ShortLived, SimWorld, Tick, 24);  // 0.4 s old
    CHECK(ShortLived.GetLiveParticleCount() == 12u);
    StepTicks(ShortLived, SimWorld, Tick, 12);  // 0.6 s old
    CHECK(ShortLived.GetLiveParticleCount() == 0u);
    CHECK(SimWorld.TryGet<world::ParticleEffectComponent>(Entity)->LiveParticles == 0u);
}

TEST_CASE("Particles: a played effect starts at its position and flies along its direction", "[particles][world]") {
    world::World SimWorld;
    world::ParticleSimulation Simulation;
    nlohmann::json Effect = BurstOnlyEffect();
    Effect["parameters"] = {{"tint", {1.0, 1.0, 1.0, 1.0}}};
    Effect["emitters"][0]["init"].push_back({{"type", "Color"}, {"color", {{"parameter", "tint"}}}});
    Effect["emitters"][0]["update"] = nlohmann::json::array({{{"type", "Acceleration"}, {"mps2", {0.0, -9.81, 0.0}}}});
    LoadEffect(Simulation, Effect);

    gameplay::GameParticles Particles(Simulation);
    const std::vector<world::ParticleParameterOverride> Red = {
        {.Name = "tint", .Value = {.Value = core::Vec4{1.0f, 0.0f, 0.0f, 1.0f}, .Size = 4u}},
    };
    Particles.Play(TestEffectPath, core::WorldPosition64{10.0, 2.0, -3.0}, core::Vec3{1.0f, 0.0f, 0.0f}, Red);
    u64 Tick = 0;
    StepTicks(Simulation, SimWorld, Tick, 1);
    std::vector<world::Particle> Spawned = AllParticles(Simulation);
    REQUIRE(Spawned.size() == 12u);
    for (const world::Particle& Value : Spawned) {
        CHECK(Value.Position.X == Catch::Approx(10.0));
        CHECK(Value.Position.Y == Catch::Approx(2.0));
        CHECK(Value.VelocityMps.x == Catch::Approx(4.0f));
        CHECK(Value.Color.y == Catch::Approx(0.0f));
    }

    StepTicks(Simulation, SimWorld, Tick, 6);
    for (const world::Particle& Value : AllParticles(Simulation)) {
        CHECK(Value.Position.X > 10.3);
        CHECK(Value.Position.Y < 2.0);  // gravity
        CHECK(Value.Position.Z == Catch::Approx(-3.0).margin(1e-4));
    }

    // A missing file and a burst of an unknown entity are dropped; the played effect goes when its particles die.
    Particles.Play("engine://particles/missing.particle.json", core::WorldPosition64{}, core::Vec3{});
    Particles.Burst(world::EntityRef{.Id = core::Uuid{7u, 7u}});
    StepTicks(Simulation, SimWorld, Tick, 1);
    CHECK(Simulation.GetPlayedInstances().size() == 1u);
    CHECK(Simulation.GetEffects().Inspect().size() == 2u);
    StepTicks(Simulation, SimWorld, Tick, 30);
    CHECK(Simulation.GetPlayedInstances().empty());
}

TEST_CASE("Particles: a played effect emits continuously for its duration", "[particles][world]") {
    world::World SimWorld;
    world::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect(
            {{"rate_per_sec", 60.0}, {"duration_sec", 0.5}},
            nlohmann::json::array({{{"type", "Lifetime"}, {"sec", 0.25}}})
        )
    );
    gameplay::GameParticles(Simulation).Play(TestEffectPath, core::WorldPosition64{}, core::Vec3{0.0f, 1.0f, 0.0f});
    u64 Tick = 0;
    StepTicks(Simulation, SimWorld, Tick, 20);
    CHECK(Simulation.GetLiveParticleCount() > 10u);
    StepTicks(Simulation, SimWorld, Tick, 30);  // past 0.5 s + 0.25 s
    CHECK(Simulation.GetLiveParticleCount() == 0u);
    CHECK(Simulation.GetPlayedInstances().empty());
}

TEST_CASE("Particles: spawning is deterministic per world seed", "[particles][world][determinism]") {
    const auto Run = [](u64 Seed) {
        world::World SimWorld(Seed);
        world::ParticleSimulation Simulation;
        LoadEffect(
            Simulation,
            OneEmitterEffect(
                {{"rate_per_sec", 45.0}, {"burst_count", 12}},
                nlohmann::json::array({
                    {{"type", "Lifetime"}, {"sec", {{"random", {0.4, 0.6}}}}},
                    {{"type", "SpawnSphere"}, {"radius_m", 0.2}},
                    {{"type", "ConeVelocity"}, {"angle_deg", 60.0}, {"speed_mps", {{"random", {2.0, 6.0}}}}},
                })
            )
        );
        const world::EntityId Entity = AddEffectEntity(SimWorld);
        Simulation.RequestBurst(SimWorld.GetUuid(Entity));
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

TEST_CASE("Particles: limits, pauses, reloads and destroyed effect entities", "[particles][world]") {
    world::World SimWorld;
    world::ParticleSimulation Simulation;
    nlohmann::json Effect = BurstOnlyEffect();
    Effect["emitters"][0]["max_particles"] = 20;
    LoadEffect(Simulation, Effect);
    const world::EntityId Entity = AddEffectEntity(SimWorld);
    const core::Uuid Id = SimWorld.GetUuid(Entity);

    u64 Tick = 0;
    // max_particles caps the pool: 12 + 12 requested, 20 kept.
    Simulation.RequestBurst(Id);
    Simulation.RequestBurst(Id);
    StepTicks(Simulation, SimWorld, Tick, 1);
    CHECK(Simulation.GetLiveParticleCount() == 20u);

    // A paused step (no time) changes nothing and keeps the request for the next step.
    const std::vector<world::Particle> BeforePause = AllParticles(Simulation);
    Simulation.RequestBurst(Id);
    Simulation.Step(SimWorld, 0.0f, Tick);
    const std::vector<world::Particle> AfterPause = AllParticles(Simulation);
    REQUIRE(AfterPause.size() == BeforePause.size());
    CHECK(AfterPause.front().AgeSec == BeforePause.front().AgeSec);
    CHECK(Simulation.Inspect()["pending_bursts"].get<usize>() == 1u);

    // A reloaded file with the same emitter names keeps the live particles and uses the new values.
    Effect["emitters"][0]["update"] = nlohmann::json::array({{{"type", "Drag"}, {"per_sec", 3.0}}});
    LoadEffect(Simulation, Effect);
    StepTicks(Simulation, SimWorld, Tick, 1);
    REQUIRE(Simulation.GetEntityInstances().size() == 1u);
    CHECK(Simulation.GetEntityInstances().begin()->second.Emitters[0].DragPerSec == Catch::Approx(3.0f));
    CHECK(Simulation.GetLiveParticleCount() == 20u);

    // Destroying the entity detaches its instance: the particles fly on until their lifetime ends, then it goes.
    REQUIRE(SimWorld.DestroyEntity(Entity));
    StepTicks(Simulation, SimWorld, Tick, 1);
    REQUIRE(Simulation.GetEntityInstances().size() == 1u);
    CHECK(Simulation.GetEntityInstances().begin()->second.Detached);
    CHECK(Simulation.GetLiveParticleCount() == 20u);
    StepTicks(Simulation, SimWorld, Tick, 40);
    CHECK(Simulation.GetEntityInstances().empty());

    // Color and size are the spawn values times the over-life multipliers.
    world::ParticleEmitterDescription Emitter{};
    Emitter.SizeOverLife.Keys = {{.LifeFraction = 0.0f, .Value = 1.0f}, {.LifeFraction = 1.0f, .Value = 3.0f}};
    Emitter.ColorOverLife.Keys = {
        {.LifeFraction = 0.0f, .Color = core::Vec4{1.0f, 0.0f, 0.0f, 1.0f}},
        {.LifeFraction = 1.0f, .Color = core::Vec4{0.0f, 0.0f, 1.0f, 0.0f}},
    };
    world::Particle Halfway{};
    Halfway.AgeSec = 0.25f;
    Halfway.LifetimeSec = 0.5f;
    Halfway.SizeM = 0.1f;
    Halfway.Color = core::Vec4{1.0f, 1.0f, 1.0f, 0.5f};
    CHECK(world::EvaluateParticleSizeM(Emitter, Halfway) == Catch::Approx(0.2f));
    const core::Vec4 Color = world::EvaluateParticleColor(Emitter, Halfway);
    CHECK(Color.x == Catch::Approx(0.5f));
    CHECK(Color.z == Catch::Approx(0.5f));
    CHECK(Color.w == Catch::Approx(0.25f));
}

TEST_CASE("Particles: the sample effect files load", "[particles][world][game_project]") {
    for (const char* Relative : {
             "games/first_person_sample/content/particles/muzzle_flash.particle.json",
             "games/first_person_sample/content/particles/impact_debris.particle.json",
             "games/third_person_sample/content/particles/goal_sparkles.particle.json",
         }) {
        INFO(Relative);
        std::ifstream File(GetContentDirectory().parent_path() / Relative);
        REQUIRE(File.is_open());
        const nlohmann::json Root = nlohmann::json::parse(File, nullptr, false, true);
        REQUIRE_FALSE(Root.is_discarded());
        world::ParticleEffectDescription Parsed{};
        std::string Error;
        CHECK(world::ParseParticleEffect(Root, Relative, Parsed, Error));
        CHECK(Error.empty());
    }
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

    [[nodiscard]] u32 LiveParticlesOf(const char* EntityName) {
        const world::EntityId Entity = Engine.GetWorld().FindEntityByName(EntityName);
        const auto* Effect = Engine.GetWorld().TryGet<world::ParticleEffectComponent>(Entity);
        return Effect != nullptr ? Effect->LiveParticles : 0u;
    }

    // Live particles of the played effects of one file.
    [[nodiscard]] u32 PlayedParticlesOf(std::string_view EffectPath) {
        u32 Count = 0;
        const nlohmann::json Inspect = Engine.Inspect();
        for (const nlohmann::json& Instance : Inspect["particles"]["instances"]) {
            if (Instance["effect_path"].template get<std::string>() == EffectPath &&
                !Instance.contains("entity_uuid")) {
                Count += Instance["live_particles"].template get<u32>();
            }
        }
        return Count;
    }

    // Turns every effect on entities on or off; off also stops the first-person launcher playing its impact effect.
    void SetAllEffectsEnabled(bool Enabled) {
        world::World& SimWorld = Engine.GetWorld();
        SimWorld.EachDeterministic<world::ParticleEffectComponent>(
            [Enabled](world::EntityId, world::ParticleEffectComponent& Effect) {
                Effect.Enabled = Enabled;
            }
        );
        if constexpr (std::is_same_v<ModuleType, games::first_person_sample::FirstPersonSampleModule>) {
            if (!Enabled) {
                SimWorld.EachDeterministic<games::first_person_sample::ProjectileLauncherComponent>(
                    [](world::EntityId, games::first_person_sample::ProjectileLauncherComponent& Launcher) {
                        Launcher.ImpactEffectPath.clear();
                    }
                );
            }
        }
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
constexpr const char* ImpactDebrisEffect = "game://particles/impact_debris.particle.json";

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
    CHECK(Session.PlayedParticlesOf(ImpactDebrisEffect) == 0u);

    // The ball reaches the block wall 10 m ahead within half a second and throws up debris.
    u32 MostDebris = 0;
    for (int Frame = 0; Frame < 30; ++Frame) {
        REQUIRE(Session.Step(1).contains("result"));
        MostDebris = std::max(MostDebris, Session.PlayedParticlesOf(ImpactDebrisEffect));
    }
    CHECK(Session.LiveParticlesOf("MuzzleFlash") == 0u);
    CHECK(MostDebris >= 16u);
    const nlohmann::json Inspect = Session.Engine.Inspect()["particles"];
    CHECK(Inspect["effects"].size() >= 2u);
}

TEST_CASE(
    "Particles: the third-person sample sparkles over the goal",
    "[particles][game_project][third_person_sample]"
) {
    ParticleSampleSession<games::third_person_sample::ThirdPersonSampleModule> Session(ThirdPersonScene, false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Step(30).contains("result"));
    // The goal emits continuously (14 per second).
    CHECK(Session.LiveParticlesOf("GoalSparkles") > 0u);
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
        Session.SetAllEffectsEnabled(WithParticles);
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

    // Third person: the goal sparkles.
    const std::vector<CaptureStep> GoalScript = {
        {.Frames = 30, .Inputs = nlohmann::json::array(), .Name = "tps_goal_30"},
        {.Frames = 30, .Inputs = nlohmann::json::array(), .Name = "tps_goal_60"},
    };
    const auto GoalFrames =
        CaptureWithAndWithout<games::third_person_sample::ThirdPersonSampleModule>(ThirdPersonScene, GoalScript);
    if (!GoalFrames.has_value()) {
        FAIL("the third person sample did not initialize");
        return;
    }
    double GoalDifference = 0.0;
    SaveAndCompare(GoalScript, *GoalFrames, GoalDifference);
    // The sparkles are small and far from the camera, so they touch few pixels (frames without them are identical).
    CHECK(GoalDifference > 1e-6);
}
