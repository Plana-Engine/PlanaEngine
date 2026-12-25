#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "GpuArena.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/PathText.h"
#include "plana/core/Reflection.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render/TransparentOrder.h"
#include "plana/render_extract/ParticleSystems.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] particles::ParticleInstances& Instances(world::World& SimWorld) {
    return *SimWorld.TryGetResource<particles::ParticleInstances>();
}

constexpr f32 TickSec = 1.0f / 60.0f;
constexpr const char* TestEffectPath = "engine://particles/test.particle.json";

[[nodiscard]] core::Json OneEmitterEffect(
    core::Json Spawn,
    core::Json Init,
    core::Json Update = core::Json::MakeArray(),
    core::Json Render = {{"type", "Sprite"}}
) {
    return core::Json{
        {"schema_version", 1},
        {"emitters",
         core::Json::MakeArray({core::Json{
             {"name", "main"},
             {"spawn", std::move(Spawn)},
             {"init", std::move(Init)},
             {"update", std::move(Update)},
             {"render", std::move(Render)},
         }})},
    };
}

void LoadEffect(
    particles::ParticleSimulation& Simulation,
    const core::Json& Effect,
    const char* Path = TestEffectPath
) {
    if (const core::Result<void> Loaded = Simulation.GetEffects().FromJson(Path, Effect); !Loaded) {
        FAIL(Loaded.error().Message);
    }
}

world::EntityId AddEffectEntity(
    world::World& SimWorld,
    const char* Path = TestEffectPath,
    core::ParticlePlayback Playback = core::ParticlePlayback::Continuous,
    world::TransformComponent Transform = {}
) {
    const world::EntityId Entity = SimWorld.Spawn("Effect");
    SimWorld.AddOrReplace<world::TransformComponent>(Entity, Transform);
    world::ParticleEffectComponent Component{};
    Component.EffectPath = core::ParticleEffectPath(core::PathText{Path});
    Component.Playback = Playback;
    SimWorld.AddOrReplace<world::ParticleEffectComponent>(Entity, Component);
    return Entity;
}

[[nodiscard]] world::EntityId AddOnceEffectEntity(
    world::World& SimWorld,
    world::TransformComponent Transform = {},
    const char* Path = TestEffectPath
) {
    return AddEffectEntity(SimWorld, Path, core::ParticlePlayback::Once, Transform);
}

[[nodiscard]] const particles::ParticleEffectInstance& OnlyInstance(world::World& SimWorld) {
    REQUIRE(Instances(SimWorld).EntityInstances.size() == 1u);
    return Instances(SimWorld).EntityInstances.begin()->second;
}

void StepFrames(
    particles::ParticleSimulation& Simulation,
    world::World& SimWorld,
    i32 Count,
    f32 FrameDeltaSec = TickSec
) {
    for (i32 Index = 0; Index < Count; ++Index) {
        SimWorld.SetResource(world::FixedTime{.DeltaSec = FrameDeltaSec});
        SimWorld.SyncTransforms();
        render_extract::StepWorldParticles(SimWorld, Simulation);
        SimWorld.ApplyCommands();
        particles::ParticleInstances& Playing = Instances(SimWorld);
        particles::ParticleSimulation::AdvanceFrame(Playing, FrameDeltaSec, Playing.Frame + 1u);
    }
}

[[nodiscard]] core::Json BurstOnlyEffect() {
    return OneEmitterEffect(
        {{"burst_count", 12}},
        core::Json::MakeArray({
            {{"type", "Lifetime"}, {"sec", 0.5}},
            {{"type", "ConeVelocity"}, {"angle_deg", 0.0}, {"speed_mps", 4.0}},
        })
    );
}

[[nodiscard]] std::string ParseError(const core::Json& Effect) {
    const core::Result<particles::ParticleEffectDescription> Parsed =
        particles::ParseParticleEffect(Effect, TestEffectPath);
    REQUIRE_FALSE(Parsed);
    CHECK(Parsed.error().Code == core::ErrorCode::InvalidData);
    return Parsed.error().Message;
}

[[nodiscard]] particles::ParticleEffectDescription ParseValid(
    const core::Json& Effect,
    std::string_view Path = TestEffectPath
) {
    core::Result<particles::ParticleEffectDescription> Parsed = particles::ParseParticleEffect(Effect, Path);
    if (!Parsed) {
        FAIL(Parsed.error().Message);
    }
    return std::move(*Parsed);
}

}  // namespace

TEST_CASE("Particles: an effect file folds its modules into emitters", "[render][particles][world]") {
    const core::Json Effect = {
        {"schema_version", 1},
        {"emitters",
         core::Json::MakeArray({
             {
                 {"name", "flash"},
                 {"max_particles", 32},
                 {"spawn", {{"burst_count", 6}, {"rate_per_sec", 10.0}, {"duration_sec", 0.5}}},
                 {"init",
                  core::Json::MakeArray({
                      {{"type", "Lifetime"}, {"sec", {{"random", {0.1, 0.3}}}}},
                      {{"type", "SpawnSphere"}, {"radius_m", 0.2}},
                      {{"type", "ConeVelocity"}, {"angle_deg", 20.0}, {"speed_mps", 3.0}},
                      {{"type", "Size"}, {"m", 0.12}},
                      {{"type", "Color"}, {"color", {1.0, 0.5, 0.25, 1.0}}},
                  })},
                 {"update",
                  core::Json::MakeArray({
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
    const particles::ParticleEffectDescription Parsed = ParseValid(Effect);
    REQUIRE(Parsed.Emitters.size() == 2u);

    const std::vector<particles::ParticleEmitterDescription>& Defaults = Parsed.Emitters;
    const particles::ParticleEmitterDescription& Flash = Defaults[0];
    CHECK(Flash.Name == "flash");
    CHECK(Flash.MaxParticles == 32u);
    CHECK(Flash.Spawn.BurstCount == 6u);
    CHECK(Flash.Spawn.RatePerSec == Catch::Approx(10.0f));
    CHECK(Flash.Spawn.DurationSec == Catch::Approx(0.5f));
    CHECK(Flash.Lifetime.Sec.Min == Catch::Approx(0.1f));
    CHECK(Flash.Lifetime.Sec.Max == Catch::Approx(0.3f));
    CHECK(Flash.SpawnSphere.RadiusM == Catch::Approx(0.2f));
    CHECK(Flash.ConeVelocity.AngleDeg.Value == Catch::Approx(20.0f));
    CHECK(Flash.ConeVelocity.SpeedMps.Min == Catch::Approx(3.0f));
    CHECK(Flash.Color.Color.Min.y == Catch::Approx(0.5f));
    CHECK(Flash.Acceleration.Mps2.y == Catch::Approx(-9.81f));
    CHECK(Flash.Drag.PerSec == Catch::Approx(2.0f));
    CHECK(Flash.Render.BlendMode == particles::ParticleBlendMode::Additive);
    CHECK(Flash.Render.Lighting == particles::ParticleLighting::Lit);
    CHECK(Flash.Render.EmissiveNits == Catch::Approx(5000.0f));
    CHECK(Flash.Render.SortPriority == 2);
    CHECK(Flash.SizeOverLife.Scale.Evaluate(0.25f) == Catch::Approx(0.75f));
    CHECK(Flash.ColorOverLife.Color.Evaluate(0.5f).w == Catch::Approx(0.5f));
    CHECK(Flash.ColorOverLife.Color.Evaluate(2.0f).w == Catch::Approx(0.0f));
    CHECK(Defaults[1].Spawn.BurstCount == 0u);
    CHECK(Defaults[1].SizeOverLife.Scale.Evaluate(0.5f) == Catch::Approx(1.0f));
}

TEST_CASE("Particles: a wrong effect file names the place of its first problem", "[render][particles][world]") {
    const auto WithStartModule = [](core::Json Init) {
        return OneEmitterEffect(core::Json::MakeObject(), core::Json::MakeArray({std::move(Init)}));
    };
    core::Json Limits = BurstOnlyEffect();
    CHECK(ParseValid(Limits).MaxInstances == 16u);
    CHECK(ParseValid(Limits).CullDistanceM == Catch::Approx(150.0f));
    Limits["max_instances"] = 3;
    Limits["cull_distance_m"] = 40.0;
    CHECK(ParseValid(Limits).MaxInstances == 3u);
    CHECK(ParseValid(Limits).CullDistanceM == Catch::Approx(40.0f));
    Limits["max_instances"] = 0;
    CHECK(ParseError(Limits) == "max_instances: expected >= 1");
    Limits["max_instances"] = 3;
    Limits["cull_distance_m"] = 0.0;
    CHECK(ParseError(Limits) == "cull_distance_m: expected > 0");
    CHECK(
        ParseError(WithStartModule({{"type", "Spin"}})) ==
        "emitters[0].init[0].type: unknown value 'Spin' (known: Lifetime, SpawnSphere, SpawnRing, "
        "ConeVelocity, Size, Color, Rotation)"
    );
    CHECK(
        ParseError(OneEmitterEffect(
            core::Json::MakeObject(),
            core::Json::MakeArray(),
            core::Json::MakeArray({{{"type", "Size"}}})
        )) ==
        "emitters[0].update[0].type: unknown value 'Size' (known: Acceleration, Drag, Turbulence, "
        "Vortex, SizeOverLife, ColorOverLife, DepthCollision, Dissolve)"
    );
    CHECK(ParseError(WithStartModule({{"type", "Size"}, {"m", 0.1}, {"color", 1.0}}))
              .starts_with("emitters[0].init[0]: unknown key 'color'"));
    CHECK(ParseError(WithStartModule({{"type", "Size"}})).find(".m: is required") != std::string::npos);
    CHECK(
        ParseError(WithStartModule({{"type", "Size"}, {"m", {{"random", {0.3, 0.1}}}}})).find("larger") !=
        std::string::npos
    );
    CHECK(
        ParseError(
            OneEmitterEffect(
                core::Json::MakeObject(),
                core::Json::MakeArray(),
                core::Json::MakeArray(
                    {{{"type", "SizeOverLife"}, {"scale", {{"over_life", {{0.5, 1.0}, {0.2, 0.0}}}}}}}
                )
            )
        ).find("rise") != std::string::npos
    );
    CHECK(ParseError(OneEmitterEffect(
                         core::Json::MakeObject(),
                         core::Json::MakeArray(),
                         core::Json::MakeArray(),
                         {{"type", "Beam"}}
                     ))
              .starts_with("emitters[0].render.type"));
    core::Json Twice = WithStartModule({{"type", "Size"}, {"m", 0.1}});
    Twice["emitters"][0]["init"].PushBack({{"type", "Size"}, {"m", 0.2}});
    CHECK(ParseError(Twice).find("listed twice") != std::string::npos);
    core::Json OldVersion = BurstOnlyEffect();
    OldVersion["schema_version"] = 0;
    CHECK(ParseError(OldVersion).starts_with("schema_version"));
    core::Json SameNames = BurstOnlyEffect();
    SameNames["emitters"].PushBack(SameNames["emitters"][0]);
    CHECK(ParseError(SameNames).find("share this name") != std::string::npos);
}

TEST_CASE(
    "Particles: the DepthCollision module sets the bounce, friction, lifetime loss and thickness",
    "[render][particles][world]"
) {
    const auto WithUpdateModule = [](core::Json Module) {
        return OneEmitterEffect(
            core::Json::MakeObject(),
            core::Json::MakeArray(),
            core::Json::MakeArray({std::move(Module)})
        );
    };
    const core::Json Collision = {
        {"type", "DepthCollision"},
        {"bounce", 0.4},
        {"friction", 0.25},
        {"lifetime_loss", 0.1},
        {"surface_thickness_m", 0.3},
    };
    particles::ParticleEffectDescription Parsed = ParseValid(WithUpdateModule(Collision));
    const particles::ParticleDepthCollision& Read = Parsed.Emitters[0].DepthCollision;
    CHECK(Read.Enabled);
    CHECK(Read.Bounce == Catch::Approx(0.4f));
    CHECK(Read.Friction == Catch::Approx(0.25f));
    CHECK(Read.LifetimeLoss == Catch::Approx(0.1f));
    CHECK(Read.SurfaceThicknessM == Catch::Approx(0.3f));

    Parsed = ParseValid(BurstOnlyEffect());
    CHECK_FALSE(Parsed.Emitters[0].DepthCollision.Enabled);

    core::Json TooBouncy = Collision;
    TooBouncy["bounce"] = 1.5;
    CHECK(ParseError(WithUpdateModule(TooBouncy)).starts_with("emitters[0].update[0].bounce: expected 0 to 1"));
    core::Json NoThickness = Collision;
    NoThickness["surface_thickness_m"] = 0.0;
    CHECK(ParseError(WithUpdateModule(NoThickness)).starts_with("emitters[0].update[0].surface_thickness_m"));
    core::Json Missing = Collision;
    Missing.Erase("friction");
    CHECK(ParseError(WithUpdateModule(Missing)).find(".friction: is required") != std::string::npos);
}

TEST_CASE("Particles: a ring, a vortex, a delay and a sprite facing the effect read", "[render][particles][world]") {
    const auto WithRender = [](const core::Json& Render) {
        core::Json Effect = OneEmitterEffect(
            {{"burst_count", 4}, {"delay_sec", 0.75}},
            core::Json::MakeArray({{{"type", "SpawnRing"}, {"radius_m", 1.5}, {"width_m", 0.2}}}),
            core::Json::MakeArray(
                {{{"type", "Vortex"}, {"pull_mps2", 9.0}, {"swirl_mps2", 7.0}, {"end_radius_m", 0.05}}}
            ),
            Render
        );
        Effect["emitters"][0]["moves_with_effect"] = true;
        return Effect;
    };
    const core::Json Flat = {{"type", "Sprite"}, {"facing", "Effect"}};
    const particles::ParticleEffectDescription Parsed = ParseValid(WithRender(Flat));
    const particles::ParticleEmitterDescription& Emitter = Parsed.Emitters[0];
    CHECK(Emitter.MovesWithEffect);
    CHECK(Emitter.Spawn.DelaySec == Catch::Approx(0.75f));
    CHECK(Emitter.SpawnRing.RadiusM == Catch::Approx(1.5f));
    CHECK(Emitter.SpawnRing.WidthM == Catch::Approx(0.2f));
    CHECK(Emitter.Vortex.PullMps2 == Catch::Approx(9.0f));
    CHECK(Emitter.Vortex.SwirlMps2 == Catch::Approx(7.0f));
    CHECK(Emitter.Vortex.EndRadiusM == Catch::Approx(0.05f));
    CHECK(Emitter.Render.Facing == particles::ParticleFacing::Effect);
    CHECK(particles::ParticleEmitterDescription{}.Render.Facing == particles::ParticleFacing::Camera);

    core::Json Stretched = Flat;
    Stretched["velocity_stretch_sec"] = 0.1;
    CHECK(ParseError(WithRender(Stretched)).starts_with("emitters[0].render.velocity_stretch_sec: does not go with"));
}

TEST_CASE("Particles: turbulence and a standing sprite read their values", "[render][particles][world]") {
    const auto WithUpdateAndRender = [](const core::Json& Module, const core::Json& Render) {
        return OneEmitterEffect(
            core::Json::MakeObject(),
            core::Json::MakeArray(),
            core::Json::MakeArray({Module}),
            Render
        );
    };
    const core::Json Swirl = {{"type", "Turbulence"}, {"strength_mps2", 3.0}, {"scale_m", 0.4}};
    const core::Json Flame = {{"type", "Sprite"}, {"standing", {{"height_ratio", 2.5}}}};
    const particles::ParticleEffectDescription Parsed = ParseValid(WithUpdateAndRender(Swirl, Flame));
    CHECK(Parsed.Emitters[0].Turbulence.StrengthMps2 == Catch::Approx(3.0f));
    CHECK(Parsed.Emitters[0].Turbulence.ScaleM == Catch::Approx(0.4f));
    CHECK(Parsed.Emitters[0].Render.Standing.HeightRatio == Catch::Approx(2.5f));
    CHECK(particles::ParticleEmitterDescription{}.Render.Standing.HeightRatio == 0.0f);

    core::Json NoScale = Swirl;
    NoScale["scale_m"] = 0.0;
    CHECK(ParseError(WithUpdateAndRender(NoScale, Flame)).starts_with("emitters[0].update[0].scale_m"));
    core::Json Stretched = Flame;
    Stretched["velocity_stretch_sec"] = 0.1;
    CHECK(ParseError(WithUpdateAndRender(Swirl, Stretched)).starts_with("emitters[0].render.standing: has a fixed"));
    core::Json Strip = Flame;
    Strip["type"] = "Ribbon";
    CHECK(
        ParseError(WithUpdateAndRender(Swirl, Strip)).starts_with("emitters[0].render.standing: applies to a Sprite")
    );
}

TEST_CASE(
    "Particles: a sprite takes a texture, a flipbook, rotation and a velocity stretch",
    "[render][particles][world]"
) {
    const core::Json Effect = OneEmitterEffect(
        {{"burst_count", 1}},
        core::Json::MakeArray({
            {{"type", "Rotation"},
             {"angle_deg", {{"random", {0.0, 360.0}}}},
             {"speed_deg_per_sec", {{"random", {-90.0, 90.0}}}}},
        }),
        core::Json::MakeArray(),
        {{"type", "Sprite"},
         {"texture", "engine://particles/textures/smoke_puff_4x4.png"},
         {"flipbook",
          {{"columns", 4}, {"rows", 4}, {"frames_per_sec", 12.0}, {"random_start_frame", true}, {"skip_frames", 5}}},
         {"velocity_stretch_sec", 0.02}}
    );
    const particles::ParticleEffectDescription Parsed = ParseValid(Effect);
    const particles::ParticleEmitterDescription& Emitter = Parsed.Emitters.at(0);
    CHECK(Emitter.Rotation.AngleDeg.Max == Catch::Approx(360.0f));
    CHECK(Emitter.Rotation.SpeedDegPerSec.Min == Catch::Approx(-90.0f));
    CHECK(Emitter.Render.Texture.GetPath() == "engine://particles/textures/smoke_puff_4x4.png");
    CHECK(Emitter.Render.Flipbook.Columns == 4u);
    CHECK(Emitter.Render.Flipbook.Rows == 4u);
    CHECK(Emitter.Render.Flipbook.FramesPerSec == Catch::Approx(12.0f));
    CHECK(Emitter.Render.Flipbook.RandomStartFrame);
    CHECK(Emitter.Render.Flipbook.SkipFrames == 5u);
    CHECK(Emitter.Render.VelocityStretchSec == Catch::Approx(0.02f));

    const particles::ParticleEmitterDescription Plain = particles::ParticleEmitterDescription{};
    CHECK_FALSE(Plain.Render.Texture.IsSet());
    CHECK(Plain.Render.Flipbook.Columns == 1u);
    CHECK(Plain.Render.VelocityStretchSec == 0.0f);

    const auto WithRender = [](const core::Json& Render) {
        return OneEmitterEffect(core::Json::MakeObject(), core::Json::MakeArray(), core::Json::MakeArray(), Render);
    };
    CHECK(ParseError(
              WithRender({{"type", "Sprite"}, {"flipbook", {{"columns", 2}, {"rows", 2}}}})
    ).starts_with("emitters[0].render.flipbook: needs a \"texture\""));
    CHECK(ParseError(
              WithRender({{"type", "Sprite"}, {"texture", "engine://t"}, {"flipbook", {{"columns", 0}, {"rows", 2}}}})
    ).starts_with("emitters[0].render.flipbook.columns"));
    CHECK(ParseError(
              WithRender(
                  {{"type", "Sprite"},
                   {"texture", "engine://t"},
                   {"flipbook", {{"columns", 2}, {"rows", 2}, {"skip_frames", 4}}}}
              )
    ).starts_with("emitters[0].render.flipbook: \"skip_frames\" leaves no frame"));
    CHECK(
        ParseError(
            WithRender({{"type", "Sprite"}, {"texture", "engine://t"}, {"flipbook", {{"columns", 2}}}})
        ).find(".rows: is required") != std::string::npos
    );
    CHECK(ParseError(WithRender({{"type", "Sprite"}, {"texture", ""}})).starts_with("emitters[0].render.texture"));
    CHECK(ParseError(WithRender({{"type", "Sprite"}, {"velocity_stretch_sec", -1.0}}))
              .starts_with("emitters[0].render.velocity_stretch_sec"));
    CHECK(
        ParseError(
            OneEmitterEffect(
                core::Json::MakeObject(),
                core::Json::MakeArray({{{"type", "Rotation"}, {"angle_deg", 10.0}}})
            )
        ).find(".speed_deg_per_sec: is required") != std::string::npos
    );
}

TEST_CASE("Particles: six-way light brings its own textures", "[render][particles][world]") {
    const auto WithRender = [](core::Json Render) {
        Render["type"] = "Sprite";
        return OneEmitterEffect(core::Json::MakeObject(), core::Json::MakeArray(), core::Json::MakeArray(), Render);
    };
    const core::Json Smoke = {
        {"flipbook", {{"columns", 8}, {"rows", 8}, {"motion_texture", "engine://motion"}}},
        {"six_way_light",
         {{"positive_texture", "engine://positive"}, {"negative_texture", "engine://negative"}, {"self_shadow", 0.5}}},
    };
    const auto Render = ParseValid(WithRender(Smoke)).Emitters.at(0).Render;
    CHECK(Render.SixWayLight.PositiveTexture.GetPath() == "engine://positive");
    CHECK(Render.SixWayLight.NegativeTexture.GetPath() == "engine://negative");
    CHECK(Render.SixWayLight.SelfShadow == Catch::Approx(0.5f));
    CHECK(Render.Flipbook.MotionTexture.GetPath() == "engine://motion");
    CHECK_FALSE(particles::ParticleEmitterDescription{}.Render.SixWayLight.PositiveTexture.IsSet());

    core::Json OneSided = Smoke;
    OneSided["six_way_light"] = {{"positive_texture", "engine://positive"}};
    CHECK(ParseError(WithRender(OneSided)).find(".negative_texture: is required") != std::string::npos);
}

TEST_CASE("Particles: a ribbon renderer draws a strip without sprite-only keys", "[render][particles][world]") {
    const auto WithRender = [](core::Json Init, const core::Json& Render) {
        return OneEmitterEffect({{"rate_per_sec", 60.0}}, std::move(Init), core::Json::MakeArray(), Render);
    };
    const core::Json Effect = WithRender(
        core::Json::MakeArray({{{"type", "Size"}, {"m", 0.2}}}),
        {{"type", "Ribbon"},
         {"blend_mode", "Additive"},
         {"texture", "engine://particles/textures/spark_streak.png"},
         {"sort_priority", 2}}
    );
    const particles::ParticleEffectDescription Parsed = ParseValid(Effect);
    const particles::ParticleEmitterDescription& Emitter = Parsed.Emitters.at(0);
    CHECK(Emitter.Render.Type == particles::ParticleRendererType::Ribbon);
    CHECK(Emitter.Render.BlendMode == particles::ParticleBlendMode::Additive);
    CHECK(Emitter.Render.Texture.GetPath() == "engine://particles/textures/spark_streak.png");
    CHECK(Emitter.Render.SortPriority == 2);
    CHECK(particles::ParticleEmitterDescription{}.Render.Type == particles::ParticleRendererType::Sprite);

    CHECK(ParseError(
              WithRender(
                  core::Json::MakeArray(),
                  {{"type", "Ribbon"}, {"texture", "engine://t"}, {"flipbook", {{"columns", 2}, {"rows", 2}}}}
              )
    ).starts_with("emitters[0].render.flipbook: applies to a Sprite"));
    CHECK(ParseError(WithRender(core::Json::MakeArray(), {{"type", "Ribbon"}, {"velocity_stretch_sec", 0.1}}))
              .starts_with("emitters[0].render.velocity_stretch_sec: applies to a Sprite"));
    CHECK(
        ParseError(WithRender(
                       core::Json::MakeArray({{{"type", "Rotation"}, {"angle_deg", 10.0}, {"speed_deg_per_sec", 0.0}}}),
                       {{"type", "Ribbon"}}
                   ))
            .starts_with("emitters[0].init[0].type: Rotation does not apply to a Ribbon")
    );
}

TEST_CASE("Particles: a mesh renderer names a mesh and leaves the look to its material", "[render][particles][world]") {
    const auto WithRender = [](const core::Json& Render) {
        return OneEmitterEffect(
            {{"burst_count", 8}},
            core::Json::MakeArray({{{"type", "Rotation"}, {"angle_deg", 0.0}, {"speed_deg_per_sec", 360.0}}}),
            core::Json::MakeArray(),
            Render
        );
    };
    const particles::ParticleEffectDescription Parsed = ParseValid(
        WithRender({{"type", "Mesh"}, {"mesh", "engine://primitives/box"}, {"material", "engine://materials/checker"}})
    );
    const particles::ParticleEmitterDescription& Emitter = Parsed.Emitters.at(0);
    CHECK(Emitter.Render.Type == particles::ParticleRendererType::Mesh);
    CHECK(Emitter.Render.Mesh.GetPath() == "engine://primitives/box");
    CHECK(Emitter.Render.Material.GetPath() == "engine://materials/checker");
    CHECK(Emitter.Rotation.SpeedDegPerSec.Min == Catch::Approx(360.0f));

    CHECK(ParseError(WithRender({{"type", "Mesh"}})).starts_with("emitters[0].render.mesh: is required"));
    CHECK(ParseError(WithRender({{"type", "Mesh"}, {"mesh", ""}})).starts_with("emitters[0].render.mesh: expected"));
    CHECK(ParseError(WithRender({{"type", "Mesh"}, {"mesh", "m"}, {"blend_mode", "Additive"}}))
              .starts_with("emitters[0].render.blend_mode: applies to a Sprite or a Ribbon, not a Mesh"));
    CHECK(ParseError(WithRender({{"type", "Mesh"}, {"mesh", "m"}, {"texture", "t"}}))
              .starts_with("emitters[0].render.texture: applies to a Sprite or a Ribbon, not a Mesh"));
    CHECK(ParseError(WithRender({{"type", "Sprite"}, {"mesh", "m"}}))
              .starts_with("emitters[0].render.mesh: applies to a Mesh only"));
    CHECK(ParseError(WithRender({{"type", "Ribbon"}, {"material", "m"}}))
              .starts_with("emitters[0].render.material: applies to a Mesh only"));

    core::Json TooMany = WithRender({{"type", "Mesh"}, {"mesh", "engine://m"}});
    TooMany["emitters"][0]["max_particles"] = particles::ParticleMeshEmitterMaxParticles + 1u;
    CHECK(ParseError(TooMany).starts_with("emitters[0].max_particles: a Mesh emitter draws at most 4096"));

    const core::Json Colliding = OneEmitterEffect(
        {{"burst_count", 8}},
        core::Json::MakeArray(),
        core::Json::MakeArray(
            {{{"type", "DepthCollision"},
              {"bounce", 0.5},
              {"friction", 0.2},
              {"lifetime_loss", 0.0},
              {"surface_thickness_m", 0.5}}}
        ),
        {{"type", "Mesh"}, {"mesh", "engine://m"}}
    );
    CHECK(ParseError(Colliding).starts_with("emitters[0].update[0].type: DepthCollision does not apply to a Mesh"));
}

TEST_CASE("Particles: continuous emission follows the rate in game time", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect({{"rate_per_sec", 30.0}}, core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 10.0}}}))
    );
    const world::EntityId Entity = AddEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 60);
    REQUIRE(Instances(SimWorld).EntityInstances.size() == 1u);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 30u);

    StepFrames(Simulation, SimWorld, 60, TickSec * 0.5f);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 45u);
    StepFrames(Simulation, SimWorld, 10, 0.0f);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 45u);

    SimWorld.AddOrReplace<world::VisibilityComponent>(
        Entity,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    StepFrames(Simulation, SimWorld, 30);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 45u);

    const core::Json EntityBefore = SimWorld.SerializeEntity(Entity, core::FieldFilter::All);
    const u64 Key = Instances(SimWorld).EntityInstances.begin()->second.States[0].RenderKey;
    const std::vector<particles::ParticleLiveCount> Counts = {{.RenderKey = Key, .LiveParticles = 17u}};
    particles::ParticleSimulation::SetLiveParticleCounts(Instances(SimWorld), Counts);
    render_extract::StepWorldParticles(SimWorld, Simulation);
    CHECK(SimWorld.SerializeEntity(Entity, core::FieldFilter::All) == EntityBefore);
    CHECK(Instances(SimWorld).GetLiveParticleCount() == 17u);
    CHECK(
        Simulation.Inspect(Instances(SimWorld)).Find("instances")->Element(0)->Find("live_particles")->AsU64() == 17u
    );
}

TEST_CASE("Particles: a burst interval repeats the burst while the effect emits", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect(
            {{"burst_count", 5}, {"burst_interval_sec", 0.5}, {"duration_sec", 1.0}},
            core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.25}}})
        )
    );
    const world::EntityId Entity = AddEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 1, 0.25f);
    REQUIRE(Instances(SimWorld).EntityInstances.size() == 1u);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 5u);
    StepFrames(Simulation, SimWorld, 1, 0.25f);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 5u);
    StepFrames(Simulation, SimWorld, 4, 0.25f);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 15u);
    SimWorld.AddOrReplace<world::VisibilityComponent>(
        Entity,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    StepFrames(Simulation, SimWorld, 4, 0.25f);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 15u);

    SimWorld.GetCommands().Despawn(Entity);
    SimWorld.ApplyCommands();
    StepFrames(Simulation, SimWorld, 1, 0.25f);
    REQUIRE(Instances(SimWorld).EntityInstances.empty());
    const world::EntityId Once = AddOnceEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 3, 0.25f);
    CHECK(OnlyInstance(SimWorld).GetSpawnedTotal() == 10u);
    StepFrames(Simulation, SimWorld, 2, 0.25f);
    CHECK_FALSE(SimWorld.IsAlive(Once));
    REQUIRE(Instances(SimWorld).EntityInstances.size() == 1u);
    StepFrames(Simulation, SimWorld, 1, 0.25f);
    CHECK(Instances(SimWorld).EntityInstances.empty());

    CHECK(
        ParseError(OneEmitterEffect({{"burst_interval_sec", -1.0}}, core::Json::MakeArray()))
            .find("burst_interval_sec") != std::string::npos
    );
}

TEST_CASE(
    "Particles: bursts due over a long frame start at once, at most the emitter's capacity",
    "[render][particles][world]"
) {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect(
            {{"burst_count", 5}, {"burst_interval_sec", 0.5}},
            core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.25}}})
        )
    );
    AddEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 1, 10.0f);
    REQUIRE(Instances(SimWorld).EntityInstances.size() == 1u);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 5u);
    StepFrames(Simulation, SimWorld, 1, 10.0f);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 105u);

    world::World TinyWorld;
    TinyWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation TinySimulation;
    LoadEffect(
        TinySimulation,
        OneEmitterEffect(
            {{"burst_count", 1}, {"burst_interval_sec", 1e-9}},
            core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.25}}})
        )
    );
    AddEffectEntity(TinyWorld);
    StepFrames(TinySimulation, TinyWorld, 1, 0.25f);
    REQUIRE(Instances(TinyWorld).EntityInstances.size() == 1u);
    CHECK(Instances(TinyWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 1u);
    StepFrames(TinySimulation, TinyWorld, 2, 0.25f);
    CHECK(Instances(TinyWorld).EntityInstances.begin()->second.GetSpawnedTotal() == 1u + (2u * 256u));
}

TEST_CASE("Particles: a Once effect starts at its entity's place along its forward", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(Simulation, BurstOnlyEffect());

    world::TransformComponent Placed{};
    Placed.Position = core::WorldPosition64{10.0, 2.0, -3.0};
    Placed.Rotation = core::RotationFacing(core::Vec3{2.0f, 0.0f, 0.0f});
    const world::EntityId Once = AddOnceEffectEntity(SimWorld, Placed);
    StepFrames(Simulation, SimWorld, 1);
    const particles::ParticleEffectInstance& Played = OnlyInstance(SimWorld);
    CHECK(Played.Origin.X == Catch::Approx(10.0));
    CHECK(Played.Origin.Y == Catch::Approx(2.0));
    CHECK(Played.Axis.x == Catch::Approx(1.0f));
    CHECK(Played.States[0].FrameSpawnCount == 12u);
    StepFrames(Simulation, SimWorld, 1);
    CHECK_FALSE(SimWorld.IsAlive(Once));
    CHECK(OnlyInstance(SimWorld).States[0].FrameSpawnCount == 0u);

    const world::EntityId Missing =
        AddOnceEffectEntity(SimWorld, world::TransformComponent{}, "engine://particles/missing.particle.json");
    SimWorld.SendRequest(world::ParticleBurstRequest{.Effect = world::EntityRef{.Id = core::Uuid{7u, 7u}}});
    StepFrames(Simulation, SimWorld, 1);
    CHECK_FALSE(SimWorld.IsAlive(Missing));
    CHECK(Simulation.GetEffects().Inspect().Size() == 2u);
    StepFrames(Simulation, SimWorld, 30);
    CHECK(Instances(SimWorld).EntityInstances.empty());
}

TEST_CASE("Particles: a Once effect emits continuously for its duration", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect(
            {{"rate_per_sec", 60.0}, {"duration_sec", 0.5}},
            core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.25}}})
        )
    );
    const world::EntityId Once = AddOnceEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 20);
    CHECK(SimWorld.IsAlive(Once));
    CHECK(OnlyInstance(SimWorld).GetSpawnedTotal() >= 19u);
    StepFrames(Simulation, SimWorld, 20);  // past 0.5 s: no more spawns, the entity is gone, its particles finish
    CHECK_FALSE(SimWorld.IsAlive(Once));
    const u64 Spawned = OnlyInstance(SimWorld).GetSpawnedTotal();
    CHECK(Spawned >= 29u);
    CHECK(Spawned <= 31u);
    StepFrames(Simulation, SimWorld, 20);  // past 0.5 s + 0.25 s
    CHECK(Instances(SimWorld).EntityInstances.empty());
}

TEST_CASE("Particles: a delayed emitter starts later and keeps its Once effect playing", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    const core::Json Life = core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.25}}});
    core::Json Effect = OneEmitterEffect({{"burst_count", 3}}, Life);
    Effect["emitters"].PushBack(
        core::Json{
            {"name", "late_burst"},
            {"spawn", {{"burst_count", 5}, {"delay_sec", 0.5}}},
            {"init", Life},
            {"render", {{"type", "Sprite"}}},
        }
    );
    Effect["emitters"].PushBack(
        core::Json{
            {"name", "late_stream"},
            {"spawn", {{"rate_per_sec", 60.0}, {"duration_sec", 0.25}, {"delay_sec", 0.5}}},
            {"init", Life},
            {"render", {{"type", "Sprite"}}},
        }
    );
    LoadEffect(Simulation, Effect);
    const world::EntityId Once = AddOnceEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 28);
    CHECK(SimWorld.IsAlive(Once));
    CHECK(OnlyInstance(SimWorld).States[0].SpawnedTotal == 3u);
    CHECK(OnlyInstance(SimWorld).States[1].SpawnedTotal == 0u);
    CHECK(OnlyInstance(SimWorld).States[2].SpawnedTotal == 0u);
    StepFrames(Simulation, SimWorld, 6);
    CHECK(OnlyInstance(SimWorld).States[1].SpawnedTotal == 5u);
    CHECK(OnlyInstance(SimWorld).States[2].SpawnedTotal >= 2u);
    StepFrames(Simulation, SimWorld, 18);
    CHECK_FALSE(SimWorld.IsAlive(Once));
    CHECK(OnlyInstance(SimWorld).States[2].SpawnedTotal >= 14u);
    CHECK(OnlyInstance(SimWorld).States[2].SpawnedTotal <= 16u);
}

TEST_CASE("Particles: one Once effect over max_instances ends the oldest", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    core::Json Effect = OneEmitterEffect(
        {{"rate_per_sec", 60.0}, {"duration_sec", 1.0}},
        core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.25}}})
    );
    Effect["max_instances"] = 2;
    LoadEffect(Simulation, Effect);

    const world::EntityId First = AddOnceEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 1);
    const world::EntityId Second = AddOnceEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 1);
    CHECK(SimWorld.IsAlive(First));
    const world::EntityId Third = AddOnceEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 1);
    CHECK_FALSE(SimWorld.IsAlive(First));
    CHECK(SimWorld.IsAlive(Second));
    CHECK(SimWorld.IsAlive(Third));
    CHECK(Instances(SimWorld).EntityInstances.size() == 3u);
    const world::EntityId Kept = AddEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 1);
    CHECK(SimWorld.IsAlive(Second));
    CHECK(SimWorld.IsAlive(Third));
    CHECK(SimWorld.IsAlive(Kept));
}

TEST_CASE("Particles: pauses, reloads and destroyed effect entities", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    core::Json Effect = BurstOnlyEffect();
    Effect["emitters"][0]["max_particles"] = 20;
    LoadEffect(Simulation, Effect);
    const world::EntityId Entity = AddEffectEntity(SimWorld);

    SimWorld.SendRequest(world::ParticleBurstRequest{.Effect = SimWorld.MakeRef(Entity)});
    SimWorld.SendRequest(world::ParticleBurstRequest{.Effect = SimWorld.MakeRef(Entity)});
    StepFrames(Simulation, SimWorld, 1);
    REQUIRE(Instances(SimWorld).EntityInstances.size() == 1u);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.States[0].FrameSpawnCount == 24u);
    const u64 FirstKey = Instances(SimWorld).EntityInstances.begin()->second.States[0].RenderKey;
    const u32 FirstSeed = particles::MakeParticleSpawnSeed(OnlyInstance(SimWorld), 0u);

    SimWorld.SendRequest(world::ParticleBurstRequest{.Effect = SimWorld.MakeRef(Entity)});
    StepFrames(Simulation, SimWorld, 1, 0.0f);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.States[0].FrameSpawnCount == 0u);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.PendingBursts == 1u);
    StepFrames(Simulation, SimWorld, 1);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.States[0].FrameSpawnCount == 12u);
    CHECK(particles::MakeParticleSpawnSeed(OnlyInstance(SimWorld), 0u) != FirstSeed);

    Effect["emitters"][0]["update"] = core::Json::MakeArray({{{"type", "Drag"}, {"per_sec", 3.0}}});
    LoadEffect(Simulation, Effect);
    StepFrames(Simulation, SimWorld, 1);
    const particles::ParticleEffectInstance& Reloaded = Instances(SimWorld).EntityInstances.begin()->second;
    CHECK(Reloaded.Emitters[0].Drag.PerSec == Catch::Approx(3.0f));
    CHECK(Reloaded.States[0].RenderKey != FirstKey);
    CHECK(Reloaded.States[0].SpawnedTotal == 0u);
    CHECK(Reloaded.AgeSec == Catch::Approx(TickSec));
    const u64 ReloadedKey = Reloaded.States[0].RenderKey;
    Effect["emitters"][0]["name"] = "renamed";
    LoadEffect(Simulation, Effect);
    StepFrames(Simulation, SimWorld, 1);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.States[0].RenderKey != ReloadedKey);

    REQUIRE(SimWorld.IsAlive(Entity));
    SimWorld.Despawn(Entity);
    StepFrames(Simulation, SimWorld, 1);
    REQUIRE(Instances(SimWorld).EntityInstances.size() == 1u);
    CHECK(Instances(SimWorld).EntityInstances.begin()->second.Detached);
    StepFrames(Simulation, SimWorld, 40);
    CHECK(Instances(SimWorld).EntityInstances.empty());
}

TEST_CASE("Particles: a frame keeps every step taken for it", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect(
            {{"rate_per_sec", 120.0}},
            core::Json::MakeArray({core::Json{{"type", "Lifetime"}, {"sec", 0.5}}})
        )
    );
    AddEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 1);
    particles::ParticleInstances& Playing = Instances(SimWorld);
    const u64 Frame = Playing.Frame + 1u;
    for (i32 Tick = 0; Tick < 3; ++Tick) {
        particles::ParticleSimulation::AdvanceFrame(Playing, TickSec, Frame);
    }
    REQUIRE(Playing.FrameSteps.size() == 3u);
    std::set<u32> Seeds;
    for (const particles::ParticleStep& Step : Playing.FrameSteps) {
        CHECK(Step.DeltaSec == TickSec);
        REQUIRE(Step.Spawns.size() == 1u);
        CHECK(Step.Spawns[0].Count == 2u);
        Seeds.insert(Step.Spawns[0].Seed);
    }
    CHECK(Seeds.size() == 3u);

    particles::ParticleSimulation::AdvanceFrame(Playing, TickSec, Frame + 1u);
    CHECK(Playing.FrameSteps.size() == 1u);
}

TEST_CASE(
    "Particles: instances put back from a snapshot leave the drawn particles behind",
    "[render][particles][world]"
) {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(
        Simulation,
        OneEmitterEffect(
            {{"rate_per_sec", 120.0}},
            core::Json::MakeArray({core::Json{{"type", "Lifetime"}, {"sec", 0.5}}})
        )
    );
    AddEffectEntity(SimWorld);
    StepFrames(Simulation, SimWorld, 3);
    particles::ParticleInstances& Playing = Instances(SimWorld);
    CHECK(Playing.GetLongestLifetimeSec() == 0.5f);
    const particles::ParticleEmitterState Before = Playing.EntityInstances.begin()->second.States[0];
    Simulation.DropDrawnParticles(Playing);
    const particles::ParticleEmitterState& After = Playing.EntityInstances.begin()->second.States[0];
    CHECK(After.RenderKey != Before.RenderKey);
    CHECK(After.SpawnedTotal == Before.SpawnedTotal);
    CHECK(After.SpawnCarry == Before.SpawnCarry);
    CHECK(Playing.FrameSteps.empty());
}

TEST_CASE("Particles: an effect played again spawns the same particles", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    const core::Json Effect =
        OneEmitterEffect({{"rate_per_sec", 90.0}}, core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.5}}}));
    LoadEffect(Simulation, Effect);
    AddEffectEntity(SimWorld);
    const auto PlaySpawns = [&] {
        std::vector<std::pair<u32, u32>> Spawns;
        for (i32 Frame = 0; Frame < 6; ++Frame) {
            StepFrames(Simulation, SimWorld, 1);
            const particles::ParticleEffectInstance& Instance = OnlyInstance(SimWorld);
            Spawns.emplace_back(Instance.States[0].FrameSpawnCount, particles::MakeParticleSpawnSeed(Instance, 0u));
        }
        return Spawns;
    };
    const std::vector<std::pair<u32, u32>> First = PlaySpawns();
    CHECK(First.front().first == 1u);

    LoadEffect(Simulation, Effect);
    CHECK(PlaySpawns() == First);

    particles::ParticleSimulation::Clear(Instances(SimWorld));
    CHECK(PlaySpawns() == First);
}

TEST_CASE("Particles: a Repeat effect plays again the same way after its last particle", "[render][particles][world]") {
    world::World SimWorld;
    SimWorld.SetResource(particles::ParticleInstances{});
    particles::ParticleSimulation Simulation;
    LoadEffect(Simulation, BurstOnlyEffect());
    const world::EntityId Entity = AddOnceEffectEntity(SimWorld);
    SimWorld.Get<world::ParticleEffectComponent>(Entity).Playback = core::ParticlePlayback::Repeat;

    StepFrames(Simulation, SimWorld, 1);
    REQUIRE(OnlyInstance(SimWorld).States[0].FrameSpawnCount == 12u);
    const u32 FirstSeed = particles::MakeParticleSpawnSeed(OnlyInstance(SimWorld), 0u);
    i32 FramesToRepeat = 0;
    while (OnlyInstance(SimWorld).States[0].FrameSpawnCount == 0u || FramesToRepeat == 0) {
        StepFrames(Simulation, SimWorld, 1);
        ++FramesToRepeat;
        REQUIRE(SimWorld.IsAlive(Entity));
        REQUIRE(FramesToRepeat < 60);
    }
    CHECK(FramesToRepeat >= 30);
    CHECK(FramesToRepeat <= 31);
    CHECK(OnlyInstance(SimWorld).States[0].FrameSpawnCount == 12u);
    CHECK(particles::MakeParticleSpawnSeed(OnlyInstance(SimWorld), 0u) == FirstSeed);
}

TEST_CASE("Particles: a hidden effect emits nothing, not even its burst", "[render][particles][world]") {
    for (const core::ParticlePlayback Playback : {core::ParticlePlayback::Once, core::ParticlePlayback::Repeat}) {
        particles::ParticleSimulation Simulation;
        world::World SimWorld;
        SimWorld.SetResource(particles::ParticleInstances{});
        LoadEffect(Simulation, BurstOnlyEffect());
        const world::EntityId Entity = AddEffectEntity(SimWorld, TestEffectPath, Playback);
        SimWorld.AddOrReplace<world::VisibilityComponent>(
            Entity,
            world::VisibilityComponent{.Value = world::Visibility::Hidden}
        );
        StepFrames(Simulation, SimWorld, 1);
        CHECK(OnlyInstance(SimWorld).States[0].SpawnedTotal == 0u);
        StepFrames(Simulation, SimWorld, 20);
        CHECK(OnlyInstance(SimWorld).States[0].SpawnedTotal == 0u);
    }
}

TEST_CASE("Particles: GPU slot ranges are first fit and merge when freed", "[render][particles]") {
    render::RangeAllocator Slots{100u};
    const auto Allocate = [&Slots](u32 Count) {
        return Slots.Allocate(Count).transform([](render::ArenaRange Range) {
            return Range.Offset;
        });
    };
    CHECK(Allocate(40u) == std::optional<u32>{0u});
    CHECK(Allocate(40u) == std::optional<u32>{40u});
    CHECK_FALSE(Allocate(40u).has_value());
    CHECK(Slots.GetUsedEnd() == 80u);
    Slots.Free({.Offset = 0u, .Count = 40u});
    CHECK(Allocate(30u) == std::optional<u32>{0u});
    Slots.Free({.Offset = 40u, .Count = 40u});
    CHECK(Slots.GetUsedEnd() == 30u);
    CHECK(Allocate(70u) == std::optional<u32>{30u});
    CHECK_FALSE(Allocate(1u).has_value());
    Slots.Free({.Offset = 30u, .Count = 70u});
    Slots.Free({.Offset = 0u, .Count = 30u});
    CHECK(Allocate(100u) == std::optional<u32>{0u});
}

TEST_CASE("Particles: emitters draw between transparent surfaces by priority, then distance", "[render][particles]") {
    using render::TransparentOrderItem;
    const auto Surface = [](u32 Index, f32 Distance) {
        return TransparentOrderItem{
            .SortPriority = 0,
            .CameraDistanceSquared = Distance * Distance,
            .TieKey = Index,
            .ParticleEmitter = false,
            .Index = Index,
        };
    };
    const auto Emitter = [](u32 Index, f32 Distance, i32 Priority) {
        return TransparentOrderItem{
            .SortPriority = Priority,
            .CameraDistanceSquared = Distance * Distance,
            .TieKey = Index,
            .ParticleEmitter = true,
            .Index = Index,
        };
    };

    {
        const std::vector<TransparentOrderItem> Items{
            Emitter(0u, 2.0f, 0),
            Surface(0u, 5.0f),
            Emitter(1u, 8.0f, 0),
            Emitter(2u, 7.0f, 0)
        };
        const std::vector<render::TransparentRun> Runs = render::OrderTransparentRuns(Items);
        REQUIRE(Runs.size() == 3u);
        CHECK(Runs[0].ParticleEmitters);
        CHECK(Runs[0].Indices == std::vector<u32>{1u, 2u});
        CHECK_FALSE(Runs[1].ParticleEmitters);
        CHECK(Runs[1].Indices == std::vector<u32>{0u});
        CHECK(Runs[2].ParticleEmitters);
        CHECK(Runs[2].Indices == std::vector<u32>{0u});
    }
    {
        const std::vector<TransparentOrderItem> Items{
            Surface(0u, 1.0f),
            Surface(1u, 3.0f),
            Emitter(0u, 9.0f, 1),
            Emitter(1u, 4.0f, 0)
        };
        const std::vector<render::TransparentRun> Runs = render::OrderTransparentRuns(Items);
        REQUIRE(Runs.size() == 3u);
        CHECK(Runs[0].ParticleEmitters);
        CHECK(Runs[0].Indices == std::vector<u32>{1u});
        CHECK_FALSE(Runs[1].ParticleEmitters);
        CHECK(Runs[1].Indices == std::vector<u32>{1u, 0u});
        CHECK(Runs[2].ParticleEmitters);
        CHECK(Runs[2].Indices == std::vector<u32>{0u});
    }
    {
        const std::vector<TransparentOrderItem> Items{Emitter(0u, 9.0f, 1), Emitter(1u, 4.0f, 0)};
        const std::vector<render::TransparentRun> Runs = render::OrderTransparentRuns(Items);
        REQUIRE(Runs.size() == 2u);
        CHECK(Runs[0].Indices == std::vector<u32>{1u});
        CHECK(Runs[1].Indices == std::vector<u32>{0u});
    }
    {
        std::vector<TransparentOrderItem> Items;
        for (u32 Index = 0; Index <= render::TransparentParticleRunMax; ++Index) {
            const f32 Distance = 10.0f + 2.0f * static_cast<f32>(Index);
            Items.push_back(Emitter(Index, Distance, 0));
            Items.push_back(Surface(Index, Distance + 1.0f));
        }
        const std::vector<render::TransparentRun> Runs = render::OrderTransparentRuns(Items);
        REQUIRE(Runs.size() == 2u);
        CHECK_FALSE(Runs[0].ParticleEmitters);
        CHECK(Runs[0].Indices.size() == render::TransparentParticleRunMax + 1u);
        CHECK(Runs[1].ParticleEmitters);
        CHECK(Runs[1].Indices.size() == render::TransparentParticleRunMax + 1u);
    }
}

TEST_CASE("Particles: the sample effect files load", "[render][particles][world][game_project]") {
    for (const char* Relative : {
             "games/first_person_sample/content/particles/muzzle_flash.particle.json",
             "games/first_person_sample/content/particles/impact_debris.particle.json",
             "content/particles/campfire.particle.json",
             "content/particles/explosion.particle.json",
             "content/particles/smoke_column.particle.json",
         }) {
        INFO(Relative);
        const core::Json Root = test::ReadJsonFile(test::GetContentDirectory().parent_path() / Relative);
        REQUIRE(Root.IsObject());
        const particles::ParticleEffectDescription Parsed = ParseValid(Root, Relative);
        for (const particles::ParticleEmitterDescription& Emitter : Parsed.Emitters) {
            for (const core::TexturePath& Texture : {
                     Emitter.Render.Texture,
                     Emitter.Render.Flipbook.MotionTexture,
                     Emitter.Render.SixWayLight.PositiveTexture,
                     Emitter.Render.SixWayLight.NegativeTexture,
                 }) {
                const std::string& TexturePath = Texture.GetPath();
                if (TexturePath.empty()) {
                    continue;
                }
                INFO(TexturePath);
                constexpr std::string_view EngineRoot = "engine://";
                REQUIRE(TexturePath.starts_with(EngineRoot));
                CHECK(std::filesystem::exists(test::GetContentDirectory() / TexturePath.substr(EngineRoot.size())));
            }
        }
    }
}

namespace {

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
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.InitialScenePath = ScenePath;
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;
        Config.Window.Width = 640;
        Config.Window.Height = 360;
        Initialized = Engine.Initialize(Config, &Module).has_value();
        if (Initialized) {
            Dispatcher.emplace(Commands, "test");
        }
    }
    ~ParticleSampleSession() {
        Dispatcher.reset();
        Engine.Shutdown();
        core::Logger::SetConsoleEnabled(PreviousConsole);
    }
    ParticleSampleSession(const ParticleSampleSession&) = delete;
    ParticleSampleSession& operator=(const ParticleSampleSession&) = delete;

    core::Json Step(i32 Frames, core::Json Inputs = core::Json::MakeArray()) {
        core::Json Params = {{"frames", Frames}};
        if (!Inputs.IsEmpty()) {
            Params["inputs"] = std::move(Inputs);
        }
        if (!Dispatcher.has_value()) {
            return core::Json::MakeObject();
        }
        return Dispatcher->ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "sim_step"},
            {"params", std::move(Params)},
        });
    }

    [[nodiscard]] u64 SpawnedParticlesOf(const char* EntityName) {
        const world::EntityId Entity = Engine.GetWorld().FindEntityByName(EntityName);
        const std::string Uuid = Engine.GetWorld().GetUuid(Entity).ToString();
        u64 Count = 0;
        const core::Json Inspect = Engine.Inspect();
        for (const core::Json& Instance : Inspect["particles"]["instances"].Elements()) {
            if (Instance.StringOr("entity_uuid") == Uuid) {
                REQUIRE(Instance["spawned_total"].IsNumber());
                Count += Instance["spawned_total"].AsU64().value_or(0);
            }
        }
        return Count;
    }

    [[nodiscard]] u64 ParticlesOfEffect(std::string_view EffectPath) {
        u64 Count = 0;
        const core::Json Inspect = Engine.Inspect();
        for (const core::Json& Instance : Inspect["particles"]["instances"].Elements()) {
            if (Instance.StringOr("effect_path") == EffectPath) {
                REQUIRE(Instance["spawned_total"].IsNumber());
                Count += Instance["spawned_total"].AsU64().value_or(0);
            }
        }
        return Count;
    }

    void SetAllEffectsEnabled(bool Enabled) {
        world::World& SimWorld = Engine.GetWorld();
        std::vector<world::EntityId> Effects;
        SimWorld.Each<world::ParticleEffectComponent>(
            [&Effects](world::EntityId Entity, const world::ParticleEffectComponent&) {
                Effects.push_back(Entity);
            }
        );
        const world::Visibility Shown = Enabled ? world::Visibility::Inherited : world::Visibility::Hidden;
        for (const world::EntityId Effect : Effects) {
            SimWorld.AddOrReplace<world::VisibilityComponent>(Effect, world::VisibilityComponent{.Value = Shown});
        }
        if constexpr (std::is_same_v<ModuleType, games::first_person_sample::FirstPersonSampleModule>) {
            if (!Enabled) {
                SimWorld.Each<games::first_person_sample::ProjectileLauncherComponent>(
                    [](world::EntityId, games::first_person_sample::ProjectileLauncherComponent& Launcher) {
                        Launcher.ImpactEffect = {};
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
    agent::EditorCommandRegistry Commands{Engine};
    std::optional<agent::AgentDispatcher> Dispatcher;
};

[[nodiscard]] core::Json OneAction(const char* Action) {
    return core::Json::MakeArray({core::Json{{"actions", {Action}}}});
}

constexpr const char* FirstPersonScene = "game://scenes/first_person_sample.scene.json";
constexpr const char* ImpactDebrisEffect = "game://particles/impact_debris.particle.json";

}  // namespace

TEST_CASE(
    "Particles: the first-person sample bursts a muzzle flash and impact debris",
    "[render][particles][game_project][first_person_sample]"
) {
    ParticleSampleSession<games::first_person_sample::FirstPersonSampleModule> Session(FirstPersonScene, false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Step(30).Contains("result"));
    CHECK(Session.SpawnedParticlesOf("MuzzleFlash") == 0u);

    REQUIRE(Session.Step(1, OneAction("primary_action")).Contains("result"));
    CHECK(Session.SpawnedParticlesOf("MuzzleFlash") == 10u);
    CHECK(Session.ParticlesOfEffect(ImpactDebrisEffect) == 0u);

    u64 MostDebris = 0;
    for (i32 Frame = 0; Frame < 30; ++Frame) {
        REQUIRE(Session.Step(1).Contains("result"));
        MostDebris = std::max(MostDebris, Session.ParticlesOfEffect(ImpactDebrisEffect));
    }
    CHECK(Session.SpawnedParticlesOf("MuzzleFlash") == 10u);
    CHECK(MostDebris >= 16u);
    const core::Json Inspect = Session.Engine.Inspect()["particles"];
    CHECK(Inspect["effects"].Size() >= 2u);
}

TEST_CASE(
    "Particles: an effect farther than its cull_distance_m from the camera is not drawn",
    "[render][particles][game_project][first_person_sample]"
) {
    ParticleSampleSession<games::first_person_sample::FirstPersonSampleModule> Session(FirstPersonScene, false);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Step(1).Contains("result"));
    const core::WorldPosition64 Camera = Session.Engine.BuildWorldRenderScene().Camera.WorldOrigin;
    world::World& SimWorld = Session.Engine.GetWorld();
    for (const f64 AheadM : {140.0, 160.0}) {
        world::TransformComponent Placed{};
        Placed.Position = core::WorldPosition64{Camera.X + AheadM, Camera.Y, Camera.Z};
        AddEffectEntity(SimWorld, ImpactDebrisEffect, core::ParticlePlayback::Continuous, Placed);
    }
    REQUIRE(Session.Step(1).Contains("result"));
    const render::RenderScene Scene = Session.Engine.BuildWorldRenderScene();
    const auto EmittersAt = [&Scene, &Camera](f64 AheadM) {
        return std::ranges::count_if(Scene.ParticleEmitters, [&](const render::RenderParticleEmitter& Emitter) {
            return std::abs(Emitter.Origin.X - (Camera.X + AheadM)) < 1e-3;
        });
    };
    CHECK(EmittersAt(140.0) > 0);
    CHECK(EmittersAt(160.0) == 0);
}

namespace {

struct CaptureStep {
    i32 Frames = 0;
    core::Json Inputs = core::Json::MakeArray();
    std::string Name;
};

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
        REQUIRE(Session.Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
        test::StepJoinTick(Session.Engine);  // The gun and its muzzle flash spawn with the player's character.
        Session.SetAllEffectsEnabled(WithParticles);
        for (usize Index = 0; Index < Script.size(); ++Index) {
            REQUIRE(Session.Step(Script[Index].Frames, Script[Index].Inputs).Contains("result"));
            render::ImageRgba8& Target = WithParticles ? Frames[Index].first : Frames[Index].second;
            REQUIRE(Session.Engine.RenderAndCaptureOffscreen(Target, true));
        }
        const rhi::ValidationStats Validation = Session.Engine.TryGetRenderer()->GetDevice().GetValidationStats();
        CHECK(Validation.ErrorCount == 0u);
        if (WithParticles) {
            CHECK(
                test::ValueOf(
                    Session.Engine.TryGetRenderer()->Inspect()["last_frame_stats"]["particle_slots"].AsU32()
                ) > 0u
            );
            REQUIRE(Session.Step(3).Contains("result"));
            CHECK(test::ValueOf(Session.Engine.Inspect()["particles"]["live_particles"].AsU64()) > 0u);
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
        test::SaveTestImage(std::format("particles_{}_with", Script[Index].Name), Frames[Index].first);
        test::SaveTestImage(std::format("particles_{}_without", Script[Index].Name), Frames[Index].second);
        const double Difference = test::MeanAbsoluteDifference(Frames[Index].first, Frames[Index].second);
        UNSCOPED_INFO(Script[Index].Name << " mean difference " << Difference);
        OutLargestDifference = std::max(OutLargestDifference, Difference);
    }
}

}  // namespace

TEST_CASE("Particles: the particle pass draws the sample effects", "[render][particles][gpu]") {
    const std::vector<CaptureStep> ShotScript = {
        {.Frames = 30, .Inputs = core::Json::MakeArray(), .Name = "fps_ready"},
        {.Frames = 1, .Inputs = OneAction("primary_action"), .Name = "fps_muzzle_1"},
        {.Frames = 1, .Inputs = core::Json::MakeArray(), .Name = "fps_muzzle_2"},
        {.Frames = 18, .Inputs = core::Json::MakeArray(), .Name = "fps_impact_20"},
        {.Frames = 4, .Inputs = core::Json::MakeArray(), .Name = "fps_impact_24"},
        {.Frames = 6, .Inputs = core::Json::MakeArray(), .Name = "fps_impact_30"},
    };
    const auto ShotFrames =
        CaptureWithAndWithout<games::first_person_sample::FirstPersonSampleModule>(FirstPersonScene, ShotScript);
    if (!ShotFrames.has_value()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle render test");
        return;
    }
    double ShotDifference = 0.0;
    SaveAndCompare(ShotScript, *ShotFrames, ShotDifference);
    CHECK(test::MeanAbsoluteDifference((*ShotFrames)[0].first, (*ShotFrames)[0].second) < 1e-3);
    CHECK(test::MeanAbsoluteDifference((*ShotFrames)[1].first, (*ShotFrames)[1].second) > 1e-4);
    CHECK(ShotDifference > 1e-4);
}

namespace {

[[nodiscard]] render::RenderParticleEmitter TestSprite(u64 Key) {
    render::RenderParticleEmitter Sprite{};
    Sprite.Key = Key;
    Sprite.MaxParticles = 1u;
    Sprite.Origin = core::WorldPosition64{0.0, 0.0, -3.0};
    Sprite.LifetimeSec = core::Vec2{1000.0f, 1000.0f};
    Sprite.SizeM = core::Vec2{0.8f, 0.8f};
    Sprite.ColorMin = core::Vec4{0.5f, 0.5f, 0.5f, 1.0f};
    Sprite.ColorMax = Sprite.ColorMin;
    Sprite.Lit = true;
    return Sprite;
}

[[nodiscard]] render::RenderParticleStep StepSpawning(
    const std::vector<render::RenderParticleEmitter>& Emitters,
    u32 Count,
    core::Vec3 Axis = core::Axis::Forward,
    u32 Seed = 0u
) {
    render::RenderParticleStep Step{.DeltaSec = TickSec};
    for (const render::RenderParticleEmitter& Emitter : Emitters) {
        Step.Spawns.push_back(
            {.EmitterKey = Emitter.Key, .Count = Count, .Seed = Seed, .Origin = Emitter.Origin, .Axis = Axis}
        );
    }
    return Step;
}

[[nodiscard]] render::ImageRgba8 RenderSprites(
    render::Renderer& TargetRenderer,
    std::vector<render::RenderParticleEmitter> Emitters,
    std::vector<render::RenderLocalLight> Lights = {},
    const render::RenderVolumetricSettings& Volumetrics = {},
    core::Vec3 Axis = core::Axis::Forward
) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.IblIntensity = 0.3f;
    Scene.ParticleSteps = {StepSpawning(Emitters, 1u, Axis)};
    Scene.ParticleEmitters = std::move(Emitters);
    Scene.LocalLights = std::move(Lights);
    Scene.Volumetrics = Volumetrics;
    for (u64 Serial = 1; Serial <= 2; ++Serial) {
        Scene.ParticleFrame = Serial;
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    return Image;
}

[[nodiscard]] double CenterChannelMean(const render::ImageRgba8& Image, usize Channel) {
    const u32 Left = Image.Width * 9u / 20u;
    const u32 Top = Image.Height * 9u / 20u;
    double Sum = 0.0;
    u32 Count = 0;
    for (u32 Y = Top; Y < Image.Height - Top; ++Y) {
        for (u32 X = Left; X < Image.Width - Left; ++X) {
            Sum += Image.Pixels[((static_cast<usize>(Y) * Image.Width) + X) * 4u + Channel];
            ++Count;
        }
    }
    return Sum / std::max(Count, 1u);
}

}  // namespace

TEST_CASE(
    "Particles: lit sprites take the local lights; textures fall back; motion stretches",
    "[render][particles][gpu]"
) {
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle lighting test");
    }

    const render::ImageRgba8 Unlit = RenderSprites(TargetRenderer, {TestSprite(1u)});
    render::RenderLocalLight Red{};
    Red.WorldPosition = core::WorldPosition64{0.0, 0.3, -2.4};
    Red.Color = core::Vec3{1.0f, 0.0f, 0.0f};
    Red.Intensity = 20.0f;
    Red.RangeM = 4.0f;
    const render::ImageRgba8 RedLit = RenderSprites(TargetRenderer, {TestSprite(1u)}, {Red});
    test::SaveTestImage("particles_local_light_without", Unlit);
    test::SaveTestImage("particles_local_light_with", RedLit);
    UNSCOPED_INFO("red " << CenterChannelMean(Unlit, 0u) << " -> " << CenterChannelMean(RedLit, 0u));
    CHECK(CenterChannelMean(RedLit, 0u) > CenterChannelMean(Unlit, 0u) + 10.0);
    CHECK(CenterChannelMean(RedLit, 2u) < CenterChannelMean(RedLit, 0u));

    render::RenderParticleEmitter Missing = TestSprite(2u);
    Missing.TexturePath = "engine://particles/textures/does_not_exist";
    Missing.FlipbookColumns = 2u;
    Missing.FlipbookRows = 2u;
    const render::ImageRgba8 Round = RenderSprites(TargetRenderer, {TestSprite(2u)});
    const render::ImageRgba8 Fallback = RenderSprites(TargetRenderer, {Missing});
    CHECK(test::MeanAbsoluteDifference(Round, Fallback) < 1e-3);

    render::RenderParticleEmitter Fast = TestSprite(3u);
    Fast.Origin = core::WorldPosition64{-0.5, 0.0, -3.0};
    const core::Vec3 Sideways{1.0f, 0.0f, 0.0f};
    Fast.SpeedMps = core::Vec2{2.0f, 2.0f};
    Fast.SizeM = core::Vec2{0.2f, 0.2f};
    Fast.EmissiveScale = 4.0f;
    const render::ImageRgba8 Round2 = RenderSprites(TargetRenderer, {Fast}, {}, {}, Sideways);
    Fast.Key = 4u;
    Fast.VelocityStretchSec = 0.4f;
    const render::ImageRgba8 Stretched = RenderSprites(TargetRenderer, {Fast}, {}, {}, Sideways);
    test::SaveTestImage("particles_stretch_without", Round2);
    test::SaveTestImage("particles_stretch_with", Stretched);
    const render::ImageRgba8 Empty = RenderSprites(TargetRenderer, {});
    CHECK(test::MeanAbsoluteDifference(Stretched, Empty) > test::MeanAbsoluteDifference(Round2, Empty) * 1.5);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
}

namespace {

struct LitRows {
    u32 Top = std::numeric_limits<u32>::max();
    u32 Bottom = 0;
};

[[nodiscard]] LitRows FindLitRows(const render::ImageRgba8& Image) {
    LitRows Rows;
    for (u32 Y = 0; Y < Image.Height; ++Y) {
        for (u32 X = 0; X < Image.Width; ++X) {
            if (Image.Pixels[((static_cast<usize>(Y) * Image.Width) + X) * 4u] > 100u) {
                Rows.Top = std::min(Rows.Top, Y);
                Rows.Bottom = std::max(Rows.Bottom, Y);
            }
        }
    }
    return Rows;
}

// Runs one emitter's burst for Ticks, drawn after each tick or, as a rewind does, all in one frame.
[[nodiscard]] render::ImageRgba8 RenderBurst(
    render::Renderer& TargetRenderer,
    const render::RenderParticleEmitter& Emitter,
    u32 Ticks,
    bool InOneFrame
) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.IblIntensity = 0.0f;
    Scene.ParticleEmitters = {Emitter};
    for (u32 Tick = 1; Tick <= Ticks; ++Tick) {
        if (Tick == 1u) {
            Scene.ParticleSteps = {StepSpawning({Emitter}, Emitter.MaxParticles, core::Axis::Up)};
        } else if (InOneFrame) {
            Scene.ParticleSteps.push_back(render::RenderParticleStep{.DeltaSec = TickSec});
        } else {
            Scene.ParticleSteps = {render::RenderParticleStep{.DeltaSec = TickSec}};
        }
        if (InOneFrame && Tick < Ticks) {
            continue;
        }
        Scene.ElapsedSec = static_cast<f32>(Tick) * TickSec;
        Scene.ParticleFrame = Emitter.Key * 1000u + Tick;
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    return Image;
}

}  // namespace

TEST_CASE("Particles: a standing sprite rises from its position", "[render][particles][gpu]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping standing sprite test");
    }
    render::RenderParticleEmitter Flame = TestSprite(40u);
    Flame.Lit = false;
    Flame.EmissiveScale = 8.0f;
    Flame.SizeM = core::Vec2{0.4f, 0.4f};
    const LitRows Centered = FindLitRows(RenderBurst(TargetRenderer, Flame, 2u, false));
    Flame.Key = 41u;
    Flame.StandingHeightRatio = 2.0f;
    const render::ImageRgba8 Image = RenderBurst(TargetRenderer, Flame, 2u, false);
    test::SaveTestImage("particles_standing", Image);
    const LitRows Standing = FindLitRows(Image);

    const u32 Middle = Image.Height / 2u;
    CHECK(Centered.Top < Middle);
    CHECK(Centered.Bottom > Middle);
    CHECK(Standing.Bottom <= Middle);
    CHECK(Standing.Bottom - Standing.Top > (Centered.Bottom - Centered.Top) * 3u / 2u);
    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE(
    "Particles: a ring leaves its middle empty, a vortex gathers it there, and a sprite can face the effect",
    "[render][particles][gpu]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle ring test");
    }
    const auto LitShare = [](const render::ImageRgba8& Image, u32 Left, u32 Right) {
        u32 Lit = 0;
        for (u32 Y = 0; Y < Image.Height; ++Y) {
            for (u32 X = Left; X < Right; ++X) {
                Lit += Image.Pixels[((static_cast<usize>(Y) * Image.Width) + X) * 4u] > 60u ? 1u : 0u;
            }
        }
        return static_cast<double>(Lit) / static_cast<double>(Image.Height * (Right - Left));
    };

    // Bursts leave along Up, so the ring lies flat and the camera sees it from the side.
    render::RenderParticleEmitter Ring = TestSprite(60u);
    Ring.Axis = core::Axis::Up;
    Ring.MaxParticles = 48u;
    Ring.Lit = false;
    Ring.EmissiveScale = 8.0f;
    Ring.SizeM = core::Vec2{0.06f, 0.06f};
    Ring.SpawnRingRadiusM = 0.8f;
    const LitRows Flat = FindLitRows(RenderBurst(TargetRenderer, Ring, 2u, false));
    CHECK(Flat.Bottom - Flat.Top < 30u);
    Ring.Key = 61u;
    Ring.VortexPullMps2 = 12.0f;
    Ring.VortexSwirlMps2 = 4.0f;
    Ring.VortexEndRadiusM = 0.05f;
    Ring.DragPerSec = 2.0f;
    const render::ImageRgba8 Start = RenderBurst(TargetRenderer, Ring, 2u, false);
    Ring.Key = 62u;
    const render::ImageRgba8 Gathered = RenderBurst(TargetRenderer, Ring, 20u, false);
    Ring.Key = 63u;
    const render::ImageRgba8 CaughtUp = RenderBurst(TargetRenderer, Ring, 20u, true);
    test::SaveTestImage("particles_ring", Start);
    test::SaveTestImage("particles_vortex", Gathered);
    CHECK(LitShare(Start, 0u, 100u) > LitShare(Gathered, 0u, 100u) * 2.0);
    CHECK(test::MeanAbsoluteDifference(Gathered, CaughtUp) < 0.0004);

    render::RenderParticleEmitter Disc = TestSprite(64u);
    Disc.Axis = core::Axis::Up;
    Disc.Lit = false;
    Disc.EmissiveScale = 8.0f;
    Disc.SizeM = core::Vec2{0.8f, 0.8f};
    const LitRows Turned = FindLitRows(RenderBurst(TargetRenderer, Disc, 2u, false));
    Disc.Key = 65u;
    Disc.FacesEffect = true;
    Disc.Origin.Y -= 0.4;
    const render::ImageRgba8 Laid = RenderBurst(TargetRenderer, Disc, 2u, false);
    test::SaveTestImage("particles_facing_effect", Laid);
    const LitRows Lying = FindLitRows(Laid);
    CHECK(Lying.Bottom > Lying.Top);
    CHECK(Lying.Bottom - Lying.Top < (Turned.Bottom - Turned.Top) / 2u);
    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE(
    "Particles: turbulence scatters particles, the same way when many ticks run in one frame",
    "[render][particles][gpu]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle turbulence test");
    }
    constexpr u32 Ticks = 30;
    render::RenderParticleEmitter Embers = TestSprite(50u);
    Embers.MaxParticles = 48u;
    Embers.Lit = false;
    Embers.EmissiveScale = 8.0f;
    Embers.SizeM = core::Vec2{0.06f, 0.06f};
    Embers.SpawnSphereRadiusM = 0.3f;
    const render::ImageRgba8 Still = RenderBurst(TargetRenderer, Embers, Ticks, false);
    Embers.Key = 51u;
    Embers.TurbulenceStrengthMps2 = 8.0f;
    Embers.TurbulenceScaleM = 0.4f;
    const render::ImageRgba8 Swirled = RenderBurst(TargetRenderer, Embers, Ticks, false);
    Embers.Key = 52u;
    const render::ImageRgba8 CaughtUp = RenderBurst(TargetRenderer, Embers, Ticks, true);
    test::SaveTestImage("particles_turbulence_without", Still);
    test::SaveTestImage("particles_turbulence_with", Swirled);
    test::SaveTestImage("particles_turbulence_caught_up", CaughtUp);

    CHECK(test::MeanAbsoluteDifference(Swirled, Still) > 0.004);
    CHECK(test::MeanAbsoluteDifference(Swirled, CaughtUp) < 0.0004);
    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
}

namespace {

[[nodiscard]] render::ImageRgba8 RenderMovingEmitter(
    render::Renderer& TargetRenderer,
    render::RenderParticleEmitter Emitter,
    i32 Frames,
    core::Vec3 From,
    core::Vec3 To,
    u32 SpawnCount = 1u
) {
    render::RenderScene Scene{};
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
    Scene.Camera.Forward = core::Vec3{0.0f, 0.0f, -1.0f};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Environment.IblIntensity = 0.3f;
    for (i32 Frame = 0; Frame < Frames; ++Frame) {
        const f32 Along = static_cast<f32>(Frame) / static_cast<f32>(std::max(Frames - 1, 1));
        const core::Vec3 Position = glm::mix(From, To, Along);
        Emitter.Origin = core::WorldPosition64{Position.x, Position.y, Position.z};
        Scene.ParticleEmitters = {Emitter};
        Scene.ParticleSteps = {StepSpawning({Emitter}, SpawnCount)};
        Scene.ParticleFrame = static_cast<u64>(Frame) + 1u;
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    return Image;
}

}  // namespace

TEST_CASE("Particles: a ribbon joins a moving emitter's particles into one strip", "[render][particles][gpu]") {
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle ribbon test");
    }

    render::RenderParticleEmitter Emitter = TestSprite(20u);
    Emitter.MaxParticles = 64u;
    Emitter.SizeM = core::Vec2{0.1f, 0.1f};
    Emitter.ColorMin = core::Vec4{0.3f, 0.8f, 1.0f, 1.0f};
    Emitter.ColorMax = Emitter.ColorMin;
    Emitter.Lit = false;
    Emitter.EmissiveScale = 2.0f;
    const core::Vec3 From{-1.2f, -0.3f, -3.0f};
    const core::Vec3 To{1.2f, 0.3f, -3.0f};
    const render::ImageRgba8 Dots = RenderMovingEmitter(TargetRenderer, Emitter, 8, From, To);
    Emitter.Key = 21u;
    Emitter.Ribbon = true;
    const render::ImageRgba8 Strip = RenderMovingEmitter(TargetRenderer, Emitter, 8, From, To);
    Emitter.Key = 22u;
    const render::ImageRgba8 Spread = RenderMovingEmitter(TargetRenderer, Emitter, 8, From, To, 4u);
    Emitter.Key = 23u;
    Emitter.TexturePath = "engine://particles/textures/spark_streak.png";
    const render::ImageRgba8 Textured = RenderMovingEmitter(TargetRenderer, Emitter, 8, From, To);
    const render::ImageRgba8 Empty = RenderSprites(TargetRenderer, {});
    test::SaveTestImage("particles_ribbon_without", Dots);
    test::SaveTestImage("particles_ribbon_with", Strip);
    test::SaveTestImage("particles_ribbon_spread", Spread);
    test::SaveTestImage("particles_ribbon_textured", Textured);
    const double DotsCover = test::MeanAbsoluteDifference(Dots, Empty);
    const double StripCover = test::MeanAbsoluteDifference(Strip, Empty);
    UNSCOPED_INFO("dots " << DotsCover << ", strip " << StripCover);
    CHECK(StripCover > DotsCover * 1.8);
    CHECK(CenterChannelMean(Strip, 2u) > CenterChannelMean(Dots, 2u) + 20.0);
    CHECK(test::MeanAbsoluteDifference(Spread, Empty) > DotsCover * 1.8);
    CHECK(test::MeanAbsoluteDifference(Textured, Empty) > 1e-3);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
}

namespace {

[[nodiscard]] render::ImageRgba8 RenderDebris(
    render::Renderer& TargetRenderer,
    const render::RenderParticleEmitter& Debris,
    i32 Frames
) {
    render::RenderScene Scene{};
    Scene.Environment.SunIntensity = 3.2f;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.6, 0.0};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.25f, -1.0f});
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.PostProcess.Bloom.Enabled = false;
    render::RenderObject Floor{};
    Floor.MeshKind = render::RenderMeshKind::Box;
    Floor.UseBindlessChecker = false;
    Floor.WorldPosition = core::WorldPosition64{0.0, -0.7, -3.0};
    Floor.Scale = core::Vec3{8.0f, 0.2f, 8.0f};
    Floor.TintColor = core::Vec4{0.7f, 0.7f, 0.72f, 1.0f};
    Scene.Objects.push_back(Floor);
    for (i32 Frame = 0; Frame < Frames; ++Frame) {
        Scene.ParticleEmitters = {Debris};
        Scene.ParticleSteps = {
            Frame == 0 ? StepSpawning({Debris}, 24u, core::Vec3{0.0f, 1.0f, 0.0f}, 7u)
                       : render::RenderParticleStep{.DeltaSec = TickSec}
        };
        Scene.ParticleFrame = static_cast<u64>(Frame) + 1u;
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    render::ImageRgba8 Image{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
    return Image;
}

}  // namespace

TEST_CASE("Particles: mesh particles draw as lit mesh instances and vanish when they die", "[render][particles][gpu]") {
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping mesh particle test");
    }

    render::RenderParticleEmitter Box = TestSprite(30u);
    Box.MeshPath = "engine://primitives/box";
    const render::ImageRgba8 Empty = RenderSprites(TargetRenderer, {});
    const render::ImageRgba8 BoxImage = RenderSprites(TargetRenderer, {Box});
    UNSCOPED_INFO("center green " << CenterChannelMean(Empty, 1u) << " -> " << CenterChannelMean(BoxImage, 1u));
    CHECK(std::abs(CenterChannelMean(BoxImage, 1u) - CenterChannelMean(Empty, 1u)) > 10.0);
    render::RenderParticleEmitter RedBox = Box;
    RedBox.Key = 31u;
    RedBox.ColorMin = core::Vec4{1.0f, 0.05f, 0.05f, 1.0f};
    RedBox.ColorMax = RedBox.ColorMin;
    const render::ImageRgba8 RedImage = RenderSprites(TargetRenderer, {RedBox});
    CHECK(CenterChannelMean(RedImage, 0u) > CenterChannelMean(RedImage, 1u) + 10.0);
    render::RenderParticleEmitter ShortLived = Box;
    ShortLived.Key = 32u;
    ShortLived.LifetimeSec = core::Vec2{0.001f, 0.001f};
    CHECK(test::MeanAbsoluteDifference(RenderSprites(TargetRenderer, {ShortLived}), Empty) < 1e-3);

    render::RenderParticleEmitter Debris{};
    Debris.Key = 40u;
    Debris.MaxParticles = 32u;
    Debris.Origin = core::WorldPosition64{0.0, -0.5, -3.0};
    Debris.ConeHalfAngleRadians = 0.6f;
    Debris.SpeedMps = core::Vec2{2.0f, 3.5f};
    Debris.LifetimeSec = core::Vec2{3.0f, 3.0f};
    Debris.SizeM = core::Vec2{0.08f, 0.18f};
    Debris.ColorMin = core::Vec4{0.45f, 0.32f, 0.22f, 1.0f};
    Debris.ColorMax = core::Vec4{0.65f, 0.55f, 0.45f, 1.0f};
    Debris.AccelerationMps2 = core::Vec3{0.0f, -9.8f, 0.0f};
    Debris.RotationSpeedRadiansPerSec = core::Vec2{3.0f, 9.0f};
    Debris.Lit = true;
    const render::ImageRgba8 Sprites = RenderDebris(TargetRenderer, Debris, 20);
    Debris.Key = 41u;
    Debris.MeshPath = "engine://primitives/box";
    const render::ImageRgba8 Meshes = RenderDebris(TargetRenderer, Debris, 20);
    test::SaveTestImage("particles_mesh_without", Sprites);
    test::SaveTestImage("particles_mesh_with", Meshes);
    UNSCOPED_INFO("sprites vs meshes " << test::MeanAbsoluteDifference(Sprites, Meshes));
    CHECK(test::MeanAbsoluteDifference(Sprites, Meshes) > 1e-3);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
}

TEST_CASE("Particles: sort priority orders emitters; fog in front dims them", "[render][particles][gpu]") {
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle order test");
    }

    const auto Glowing = [](u64 Key, f64 DepthM, core::Vec4 Color) {
        render::RenderParticleEmitter Sprite = TestSprite(Key);
        Sprite.Origin = core::WorldPosition64{0.0, 0.0, -DepthM};
        Sprite.SizeM = core::Vec2{1.6f, 1.6f};
        Sprite.ColorMin = Color;
        Sprite.ColorMax = Color;
        Sprite.Lit = false;
        Sprite.EmissiveScale = 2.0f;
        return Sprite;
    };
    render::RenderParticleEmitter Red = Glowing(10u, 5.0, core::Vec4{1.0f, 0.0f, 0.0f, 1.0f});
    const render::RenderParticleEmitter Blue = Glowing(11u, 3.0, core::Vec4{0.0f, 0.0f, 1.0f, 1.0f});
    const render::ImageRgba8 ByDistance = RenderSprites(TargetRenderer, {Red, Blue});
    Red.Key = 12u;
    Red.SortPriority = 1;
    const render::ImageRgba8 ByPriority = RenderSprites(TargetRenderer, {Red, Blue});
    test::SaveTestImage("particles_order_by_distance", ByDistance);
    test::SaveTestImage("particles_order_by_priority", ByPriority);
    UNSCOPED_INFO(
        "distance r " << CenterChannelMean(ByDistance, 0u) << " b " << CenterChannelMean(ByDistance, 2u)
                      << ", priority r " << CenterChannelMean(ByPriority, 0u) << " b "
                      << CenterChannelMean(ByPriority, 2u)
    );
    CHECK(CenterChannelMean(ByDistance, 2u) > CenterChannelMean(ByDistance, 0u) + 30.0);
    CHECK(CenterChannelMean(ByPriority, 0u) > CenterChannelMean(ByPriority, 2u) + 30.0);

    render::RenderParticleEmitter Lamp = Glowing(13u, 4.0, core::Vec4{1.0f, 1.0f, 1.0f, 1.0f});
    Lamp.EmissiveScale = 0.6f;
    const render::ImageRgba8 Clear = RenderSprites(TargetRenderer, {Lamp});
    render::RenderVolumetricSettings Fog{};
    Fog.Enabled = true;
    Fog.DensityPerM = 0.4f;
    Fog.Albedo = core::Vec3{0.0f, 0.0f, 0.0f};
    Fog.TemporalBlend = 0.0f;
    Lamp.Key = 14u;
    const render::ImageRgba8 Fogged = RenderSprites(TargetRenderer, {Lamp}, {}, Fog);
    test::SaveTestImage("particles_fog_without", Clear);
    test::SaveTestImage("particles_fog_with", Fogged);
    UNSCOPED_INFO("fog " << CenterChannelMean(Clear, 1u) << " -> " << CenterChannelMean(Fogged, 1u));
    CHECK(CenterChannelMean(Fogged, 1u) < CenterChannelMean(Clear, 1u) * 0.7);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
}

namespace {

// Smoke of sprites that live long, boxes that burst again and again, and a ribbon, side by side.
class ThreeEffectsGame {
public:
    ThreeEffectsGame() {
        std::filesystem::create_directories(Root.Path / "particles");
        std::filesystem::create_directories(Root.Path / "scenes");
        core::Json Entities = core::Json::MakeArray({
            {{"name", "Camera"},
             {"components",
              {{"Prefab", {{"path", "engine://editor/prefabs/particle_preview/night_camera.prefab.json"}}},
               {"Transform", {{"position", {0.0, 1.0, 4.0}}}}}}},
            {{"name", "Stage"},
             {"components",
              {{"Prefab", {{"path", "engine://editor/prefabs/particle_preview/night_stage.prefab.json"}}},
               {"Transform", core::Json::MakeObject()}}}},
        });
        const core::Json FadeOut = {
            {"type", "ColorOverLife"},
            {"color", {{"gradient", {{0.0, {1.0, 1.0, 1.0, 0.8}}, {1.0, {1.0, 1.0, 1.0, 0.0}}}}}},
        };
        const auto Add = [&](const char* Name, f64 X, const core::Json& Effect) {
            const std::string File = std::string("particles/") + Name + ".particle.json";
            std::ofstream(Root.Path / File) << core::ToCanonicalJsonText(Effect);
            Entities.PushBack({
                {"name", Name},
                {"components",
                 {{"ParticleEffect", {{"effect_path", "game://" + File}}},
                  {"Transform", {{"position", {X, 0.4, 0.0}}, {"rotation", {90.0, 0.0, 0.0}}}}}},
            });
        };
        Add("smoke",
            -1.2,
            OneEmitterEffect(
                {{"rate_per_sec", 20.0}},
                core::Json::MakeArray({
                    {{"type", "Lifetime"}, {"sec", {{"random", {5.0, 7.0}}}}},
                    {{"type", "ConeVelocity"}, {"angle_deg", 30.0}, {"speed_mps", {{"random", {0.1, 0.4}}}}},
                    {{"type", "Size"}, {"m", 0.3}},
                }),
                core::Json::MakeArray({FadeOut}),
                {{"type", "Sprite"}, {"texture", "engine://particles/textures/soft_circle.png"}, {"lighting", "Lit"}}
            ));
        Add("boxes",
            0.0,
            OneEmitterEffect(
                {{"burst_count", 30}, {"burst_interval_sec", 1.5}},
                core::Json::MakeArray({
                    {{"type", "Lifetime"}, {"sec", {{"random", {1.6, 2.2}}}}},
                    {{"type", "ConeVelocity"}, {"angle_deg", 25.0}, {"speed_mps", {{"random", {2.0, 4.0}}}}},
                    {{"type", "Size"}, {"m", {{"random", {0.06, 0.15}}}}},
                    {{"type", "Rotation"}, {"angle_deg", {{"random", {0.0, 360.0}}}}, {"speed_deg_per_sec", 360.0}},
                }),
                core::Json::MakeArray({{{"type", "Acceleration"}, {"mps2", {0.0, -6.0, 0.0}}}}),
                {{"type", "Mesh"}, {"mesh", "engine://primitives/box"}}
            ));
        Add("ribbon",
            1.2,
            OneEmitterEffect(
                {{"rate_per_sec", 40.0}},
                core::Json::MakeArray({
                    {{"type", "Lifetime"}, {"sec", 1.3}},
                    {{"type", "ConeVelocity"}, {"angle_deg", 0.0}, {"speed_mps", 3.0}},
                    {{"type", "Size"}, {"m", 0.14}},
                }),
                core::Json::MakeArray({{{"type", "Acceleration"}, {"mps2", {1.0, -4.0, 0.0}}}, FadeOut}),
                {{"type", "Ribbon"}, {"blend_mode", "Additive"}, {"emissive_nits", 3000.0}}
            ));
        std::ofstream(Root.Path / "scenes" / "three_effects.scene.json") << core::ToCanonicalJsonText(
            core::Json{{"schema_version", 5}, {"scene_name", "three_effects"}, {"entities", std::move(Entities)}}
        );
    }

    [[nodiscard]] runtime::RuntimeConfig Config() const {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-three-effects";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.EnableGpuValidation = true;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.GameContentRootDirectory = Root.Path.string();
        Config.InitialScenePath = "game://scenes/three_effects.scene.json";
        Config.Window.Width = 640;
        Config.Window.Height = 360;
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;
        Config.EnableHotReload = false;
        return Config;
    }

private:
    test::ScopedTemporaryDirectory Root{"plana_particle_three_effects"};
};

}  // namespace

TEST_CASE("Particles: a scene draws sprites, meshes and a ribbon side by side", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const ThreeEffectsGame Game;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Game.Config())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle scene test");
    }
    for (i32 Frame = 0; Frame < 120; ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    render::ImageRgba8 Image{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
    test::SaveTestImage("particles_three_effects", Image);

    const core::Json Particles = Engine.Inspect()["particles"];
    CHECK(Particles["instances"].Size() == 3u);
    for (const core::Json& Instance : Particles["instances"].Elements()) {
        INFO(*Instance["effect_path"].AsString());
        CHECK(test::ValueOf(Instance["live_particles"].AsU64()) > 0u);
    }
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE("Particles: a rewind shows the particles the first play showed", "[render][particles][rewind][gpu][slow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const ThreeEffectsGame Game;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Game.Config())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle rewind test");
    }
    constexpr u64 ShownTicks = 90;
    REQUIRE(Engine.StepFrames(ShownTicks) == ShownTicks);
    render::ImageRgba8 First{};
    REQUIRE(Engine.RenderAndCaptureSettled(First));
    REQUIRE(Engine.StepFrames(30) == 30u);
    render::ImageRgba8 Later{};
    REQUIRE(Engine.RenderAndCaptureSettled(Later));

    REQUIRE(Engine.RewindTo(static_cast<f64>(ShownTicks) * Engine.GetConfig().GetFixedTimestepSec()));
    while (Engine.GetRewindTimeline().Seeking) {
        REQUIRE(Engine.StepFrame());
    }
    render::ImageRgba8 Rewound{};
    REQUIRE(Engine.RenderAndCaptureSettled(Rewound));
    test::SaveTestImage("particle_rewind_first", First);
    test::SaveTestImage("particle_rewind_rewound", Rewound);
    const f64 RewoundDifference = test::MeanAbsoluteDifference(First, Rewound);
    const f64 LaterDifference = test::MeanAbsoluteDifference(First, Later);
    INFO("first look vs after the rewind " << RewoundDifference << ", vs 30 ticks later " << LaterDifference);
    CHECK(RewoundDifference < 2e-4);
    CHECK(LaterDifference > 2e-3);
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE(
    "Particles: a rewind from a keyframe spawns what the first play spawned",
    "[render][particles][rewind][slow]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const ThreeEffectsGame Game;
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config = Game.Config();
    Config.Graphics = runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));
    constexpr u64 ShownTicks = 600;
    constexpr f64 LongestLifetimeSec = 7.0;
    const f64 ShownSec = static_cast<f64>(ShownTicks) * Engine.GetConfig().GetFixedTimestepSec();
    REQUIRE(Engine.StepFrames(ShownTicks) == ShownTicks);
    const core::Json First = Engine.Inspect()["particles"]["instances"];
    REQUIRE(First.Size() == 3u);
    REQUIRE(Engine.StepFrames(30) == 30u);

    const core::Result<core::Json> Started = Engine.RewindTo(ShownSec);
    REQUIRE(Started);
    const f64 FromSec = test::ValueOf((*Started)["from_keyframe_sec"].AsF64());
    CHECK(FromSec > 0.0);
    CHECK(FromSec <= ShownSec - LongestLifetimeSec);
    while (Engine.GetRewindTimeline().Seeking) {
        REQUIRE(Engine.StepFrame());
    }
    CHECK(Engine.Inspect()["particles"]["instances"] == First);
}

TEST_CASE("Particles: captures of one moment are the same image", "[render][particles][capture][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const ThreeEffectsGame Game;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Game.Config())) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping repeated capture test");
    }
    REQUIRE(Engine.StepFrames(60) == 60u);
    render::ImageRgba8 First{};
    REQUIRE(Engine.RenderAndCaptureSettled(First));
    for (i32 Repeat = 0; Repeat < 3; ++Repeat) {
        render::ImageRgba8 Again{};
        REQUIRE(Engine.RenderAndCaptureSettled(Again));
        CHECK(test::MeanAbsoluteDifference(First, Again) < 1e-4);
    }
}

namespace {

[[nodiscard]] core::Json FallingSparksEffect(bool WithCollision) {
    core::Json Update = core::Json::MakeArray({
        {{"type", "Acceleration"}, {"mps2", {0.0, -9.8, 0.0}}},
        {{"type", "ColorOverLife"},
         {"color", {{"gradient", {{0.0, {1.0, 0.85, 0.55, 1.0}}, {1.0, {1.0, 0.35, 0.08, 1.0}}}}}}},
    });
    if (WithCollision) {
        Update.PushBack({
            {"type", "DepthCollision"},
            {"bounce", 0.35},
            {"friction", 0.3},
            {"lifetime_loss", 0.0},
            {"surface_thickness_m", 0.4},
        });
    }
    return OneEmitterEffect(
        {{"rate_per_sec", 220.0}},
        core::Json::MakeArray({
            {{"type", "Lifetime"}, {"sec", 3.0}},
            {{"type", "ConeVelocity"}, {"angle_deg", 40.0}, {"speed_mps", {{"random", {2.0, 3.5}}}}},
            {{"type", "Size"}, {"m", 0.07}},
        }),
        std::move(Update),
        {{"type", "Sprite"}, {"blend_mode", "Additive"}, {"emissive_nits", 3000.0}, {"lighting", "Unlit"}}
    );
}

[[nodiscard]] core::Json ScenePrimitive(const char* Uuid, const char* Shape, core::Vec3 Position, core::Vec3 Scale) {
    return {
        {"name", Shape},
        {"uuid", Uuid},
        {"components",
         {{"MaterialOverride", {{"tint_color", {0.45, 0.43, 0.4, 1.0}}}},
          {"Mesh", {{"cast_shadows", true}, {"mesh_asset_path", std::format("engine://primitives/{}", Shape)}}},
          {"Transform",
           {{"position", {Position.x, Position.y, Position.z}},
            {"rotation", {0.0, 0.0, 0.0}},
            {"scale", {Scale.x, Scale.y, Scale.z}}}}}},
    };
}

[[nodiscard]] core::Json DepthCollisionScene() {
    const core::Quat SunRotation = core::RotationFacing(-core::Vec3{0.35f, 0.5f, 0.8f});
    core::Json Entities = core::Json::MakeArray();
    Entities.PushBack({
        {"name", "MainCamera"},
        {"uuid", "6c1d3f0e-5a52-4f4f-9d0e-2b1d6f6b0a01"},
        {"components",
         {{"Camera", {{"is_active", true}}},
          {"Exposure", {{"ev100", 5.5}}},
          {"FreeFlyCamera", core::Json::MakeObject()},
          {"Projection", {{"far_plane_m", 100.0}, {"fov_y_deg", 50.0}, {"near_plane_m", 0.1}}},
          {"Transform",
           {{"position", {-0.4, 2.2, -5.5}}, {"rotation", {-21.1591, 180.0, 0.0}}, {"scale", {1.0, 1.0, 1.0}}}}}},
    });
    Entities.PushBack({
        {"name", "DuskSky"},
        {"uuid", "6c1d3f0e-5a52-4f4f-9d0e-2b1d6f6b0a02"},
        {"components",
         {{"DirectionalLight",
           {{"color", {0.62, 0.7, 1.0}},
            {"illuminance_lux", 40.0},
            {"shadow_cascade_count", 4},
            {"shadow_max_distance_m", 40.0},
            {"shadow_normal_bias_m", 0.02}}},
          {"Transform", {{"rotation", core::FieldCodec<core::Quat>::ToJson(SunRotation)}}},
          {"Environment",
           {{"ground_color", {0.03, 0.03, 0.035}},
            {"sky_horizon_color", {0.2, 0.16, 0.22}},
            {"sky_luminance_nits", 6.0},
            {"sky_zenith_color", {0.03, 0.05, 0.12}}}}}},
    });
    Entities.PushBack(
        ScenePrimitive("6c1d3f0e-5a52-4f4f-9d0e-2b1d6f6b0a03", "plane", {0.0f, 0.0f, 0.0f}, {20.0f, 1.0f, 20.0f})
    );
    Entities.PushBack(
        ScenePrimitive("6c1d3f0e-5a52-4f4f-9d0e-2b1d6f6b0a04", "box", {-1.3f, 0.4f, 0.0f}, {1.2f, 0.8f, 1.6f})
    );
    Entities.PushBack({
        {"name", "Sparks"},
        {"uuid", "6c1d3f0e-5a52-4f4f-9d0e-2b1d6f6b0a05"},
        {"components",
         {{"ParticleEffect", {{"effect_path", "game://particles/falling_sparks.particle.json"}}},
          {"Transform", {{"position", {-0.3, 1.6, 0.0}}, {"rotation", {90.0, 0.0, 0.0}}, {"scale", {1.0, 1.0, 1.0}}}}}},
    });
    return {{"scene_name", "particle_depth_collision"}, {"schema_version", 5}, {"entities", std::move(Entities)}};
}

[[nodiscard]] u32 BrightPixelCount(const render::ImageRgba8& Image, u8 Threshold, u32 FirstRow) {
    u32 Count = 0;
    for (usize Pixel = static_cast<usize>(FirstRow) * Image.Width;
         Pixel < static_cast<usize>(Image.Width) * Image.Height;
         ++Pixel) {
        Count += Image.Pixels[Pixel * 4u] > Threshold ? 1u : 0u;
    }
    return Count;
}

}  // namespace

TEST_CASE("Particles: DepthCollision bounces sparks off the ground and a box", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_depth_collision");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    const std::filesystem::path ScenePath = GameRoot.Path / "scenes" / "particle_depth_collision.scene.json";
    std::ofstream(ScenePath) << plana::core::ToCanonicalJsonText(DepthCollisionScene());

    std::vector<render::ImageRgba8> Frames;
    for (const bool WithCollision : {false, true}) {
        std::ofstream(GameRoot.Path / "particles" / "falling_sparks.particle.json")
            << plana::core::ToCanonicalJsonText(FallingSparksEffect(WithCollision));
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-particle-depth-collision";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.EnableGpuValidation = true;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.GameContentRootDirectory = GameRoot.Path.string();
        Config.InitialScenePath = ScenePath.string();
        Config.Window.Width = 640;
        Config.Window.Height = 360;
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;
        Config.EnableHotReload = false;
        runtime::Runtime Engine;
        if (!Engine.Initialize(Config)) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle depth collision test");
        }
        REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
        for (i32 Frame = 0; Frame < 120; ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        render::ImageRgba8& Image = Frames.emplace_back();
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        CHECK(test::ValueOf(Engine.Inspect()["particles"]["live_particles"].AsU64()) > 0u);
        CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
        Engine.Shutdown();
    }
    test::SaveTestImage("particles_depth_collision_without", Frames[0]);
    test::SaveTestImage("particles_depth_collision_with", Frames[1]);

    const u32 FirstRow = Frames[0].Height / 3u;
    const u32 Without = BrightPixelCount(Frames[0], 200u, FirstRow);
    const u32 With = BrightPixelCount(Frames[1], 200u, FirstRow);
    UNSCOPED_INFO("bright pixels in the lower two thirds without " << Without << ", with " << With);
    CHECK(With > 2u * Without + 100u);
}

TEST_CASE(
    "Particles: dissolve, UV scroll, UV distortion and alpha mask parse on a sprite",
    "[render][particles][world]"
) {
    const core::Json Dissolve = {
        {"type", "Dissolve"},
        {"texture", "engine://particles/textures/noise_perlin.png"},
        {"amount", {{"over_life", {{0.0, 0.0}, {1.0, 1.0}}}}},
        {"edge_width", 0.1},
        {"edge_color", {1.0, 0.5, 0.2}},
        {"edge_nits", 800.0},
    };
    const core::Json Render = {
        {"type", "Sprite"},
        {"texture", "engine://particles/textures/noise_perlin.png"},
        {"uv_scroll", {0.0, 0.5}},
        {"uv_distortion",
         {{"texture", "engine://particles/textures/noise_voronoi.png"}, {"strength", 0.05}, {"scroll", {0.1, 0.0}}}},
        {"alpha_mask", "engine://particles/textures/soft_circle.png"},
    };
    const particles::ParticleEffectDescription Parsed = ParseValid(
        OneEmitterEffect({{"rate_per_sec", 4.0}}, core::Json::MakeArray(), core::Json::MakeArray({Dissolve}), Render)
    );
    const particles::ParticleEmitterDescription& Emitter = Parsed.Emitters.at(0);
    CHECK(Emitter.Dissolve.Enabled);
    CHECK(Emitter.Dissolve.Texture.GetPath() == "engine://particles/textures/noise_perlin.png");
    CHECK(Emitter.Dissolve.Amount.Evaluate(0.5f) == Catch::Approx(0.5f));
    CHECK(Emitter.Dissolve.EdgeWidth == Catch::Approx(0.1f));
    CHECK(Emitter.Dissolve.EdgeColor == core::Vec3{1.0f, 0.5f, 0.2f});
    CHECK(Emitter.Dissolve.EdgeNits == Catch::Approx(800.0f));
    CHECK(Emitter.Render.UvScroll == core::Vec2{0.0f, 0.5f});
    CHECK(Emitter.Render.UvDistortion.Texture.GetPath() == "engine://particles/textures/noise_voronoi.png");
    CHECK(Emitter.Render.UvDistortion.Strength == Catch::Approx(0.05f));
    CHECK(Emitter.Render.UvDistortion.Scroll == core::Vec2{0.1f, 0.0f});
    CHECK(Emitter.Render.AlphaMask.GetPath() == "engine://particles/textures/soft_circle.png");
    CHECK_FALSE(particles::ParticleEmitterDescription{}.Dissolve.Enabled);
    CHECK_FALSE(Emitter.Dissolve.Aligned);

    const auto WithRender = [](const core::Json& Update, const core::Json& RenderBlock) {
        return OneEmitterEffect(
            {{"rate_per_sec", 4.0}},
            core::Json::MakeArray(),
            core::Json::MakeArray({Update}),
            RenderBlock
        );
    };
    const core::Json NoUpdate = {{"type", "Drag"}, {"per_sec", 0.0}};
    CHECK(ParseError(WithRender(Dissolve, {{"type", "Ribbon"}}))
              .starts_with("emitters[0].update[0].type: Dissolve applies to a Sprite only"));
    core::Json NoTexture = Dissolve;
    NoTexture.Erase("texture");
    CHECK(ParseError(WithRender(NoTexture, {{"type", "Sprite"}}))
              .starts_with("emitters[0].update[0].texture: is required"));
    CHECK(ParseError(
              WithRender(
                  NoUpdate,
                  {{"type", "Sprite"},
                   {"texture", "engine://t"},
                   {"flipbook", {{"columns", 2}, {"rows", 2}}},
                   {"uv_scroll", {0.0, 1.0}}}
              )
    ).starts_with("emitters[0].render.uv_scroll: needs a \"texture\" without a \"flipbook\""));
    CHECK(ParseError(
              WithRender(
                  NoUpdate,
                  {{"type", "Sprite"},
                   {"uv_distortion", {{"texture", "engine://particles/textures/noise_perlin.png"}, {"strength", 0.1}}}}
              )
    ).starts_with("emitters[0].render.uv_distortion: needs a \"texture\" to distort"));
    CHECK(ParseError(
              WithRender(NoUpdate, {{"type", "Ribbon"}, {"alpha_mask", "engine://particles/textures/soft_circle.png"}})
    )
              .starts_with("emitters[0].render.alpha_mask: applies to a Sprite only"));
}

namespace {

[[nodiscard]] core::Json PreviewStageScene() {
    core::Json Scene = {
        {"schema_version", 5},
        {"scene_name", "particle_material"},
        {"entities",
         core::Json::MakeArray({
             {{"name", "PreviewCamera"},
              {"components",
               {{"Prefab", {{"path", "engine://editor/prefabs/particle_preview/night_camera.prefab.json"}}},
                {"Transform", {{"position", {0.0, 1.0, 3.0}}}}}}},
             {{"name", "Stage"},
              {"components",
               {{"Prefab", {{"path", "engine://editor/prefabs/particle_preview/night_stage.prefab.json"}}},
                {"Transform", core::Json::MakeObject()}}}},
             {{"name", "Effect"},
              {"components",
               {{"ParticleEffect", {{"effect_path", "game://particles/material.particle.json"}}},
                {"Transform", {{"position", {0.0, 1.0, 0.0}}, {"rotation", {90.0, 0.0, 0.0}}}}}}},
         })},
    };
    return Scene;
}

[[nodiscard]] core::Json PreviewStageSceneWithBackdrop() {
    core::Json Scene = PreviewStageScene();
    Scene["entities"].PushBack({
        {"name", "Backdrop"},
        {"components",
         {{"MaterialOverride", {{"material_asset_path", "engine://materials/checker"}, {"uv_scale", {6.0, 4.0}}}},
          {"Mesh", {{"mesh_asset_path", "engine://primitives/plane"}}},
          {"Transform", {{"position", {0.0, 1.0, -1.0}}, {"rotation", {90.0, 0.0, 0.0}}, {"scale", {3.0, 1.0, 2.0}}}}}},
    });
    return Scene;
}

[[nodiscard]] core::Json MaterialSprite(core::Json Update, core::Json Render) {
    Render["type"] = "Sprite";
    if (!Render.Contains("blend_mode")) {
        Render["blend_mode"] = "Additive";
        Render["emissive_nits"] = 60.0;
    }
    return OneEmitterEffect(
        {{"rate_per_sec", 2.0}},
        core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 100.0}}, {{"type", "Size"}, {"m", 1.5}}}),
        std::move(Update),
        std::move(Render)
    );
}

[[nodiscard]] bool RenderMaterialEffect(
    const std::filesystem::path& GameRoot,
    const core::Json& Effect,
    render::ImageRgba8& Image
) {
    std::ofstream(GameRoot / "particles" / "material.particle.json") << plana::core::ToCanonicalJsonText(Effect);
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-particle-material";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.GameContentRootDirectory = GameRoot.string();
    Config.InitialScenePath = (GameRoot / "scenes" / "particle_material.scene.json").string();
    Config.Window.Width = 320;
    Config.Window.Height = 240;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.EnableHotReload = false;
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        return false;
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    for (i32 Frame = 0; Frame < 40; ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
    return true;
}

[[nodiscard]] u32 OrangePixelCount(const render::ImageRgba8& Image) {
    u32 Count = 0;
    for (usize Pixel = 0; Pixel < static_cast<usize>(Image.Width) * Image.Height; ++Pixel) {
        const i32 Red = Image.Pixels[Pixel * 4u];
        const i32 Blue = Image.Pixels[(Pixel * 4u) + 2u];
        Count += (Red > 150 && Red > Blue + 80) ? 1u : 0u;
    }
    return Count;
}

[[nodiscard]] core::Vec2 BrightCenter(const render::ImageRgba8& Image) {
    core::Vec2 Sum{0.0f, 0.0f};
    f32 Count = 0.0f;
    for (u32 Y = 0; Y < Image.Height; ++Y) {
        for (u32 X = 0; X < Image.Width; ++X) {
            if (Image.Pixels[((static_cast<usize>(Y) * Image.Width) + X) * 4u] > 120u) {
                Sum += core::Vec2{static_cast<f32>(X), static_cast<f32>(Y)};
                Count += 1.0f;
            }
        }
    }
    return Sum / std::max(Count, 1.0f);
}

}  // namespace

TEST_CASE("Particles: dissolve tears smoke with six-way light and takes all of it at 1", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_smoke_dissolve");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(PreviewStageSceneWithBackdrop());

    const auto Smoke = [](f64 Dissolved, f64 Opacity) {
        core::Json Update = core::Json::MakeArray({
            {{"type", "Dissolve"}, {"texture", "engine://particles/textures/noise_perlin.png"}, {"amount", Dissolved}},
            {{"type", "ColorOverLife"},
             {"color", {{"gradient", {{0.0, {1.0, 1.0, 1.0, Opacity}}, {1.0, {1.0, 1.0, 1.0, Opacity}}}}}}},
        });
        return MaterialSprite(
            std::move(Update),
            {{"blend_mode", "AlphaBlend"},
             {"flipbook", {{"columns", 8}, {"rows", 8}}},
             {"six_way_light",
              {{"positive_texture", "engine://particles/textures/smoke_billow_8x8_positive.png"},
               {"negative_texture", "engine://particles/textures/smoke_billow_8x8_negative.png"}}}}
        );
    };
    render::ImageRgba8 Empty{};
    if (!RenderMaterialEffect(GameRoot.Path, Smoke(0.0, 0.0), Empty)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping smoke dissolve test");
    }
    render::ImageRgba8 Whole{};
    render::ImageRgba8 Torn{};
    render::ImageRgba8 Gone{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, Smoke(0.0, 1.0), Whole));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, Smoke(0.5, 1.0), Torn));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, Smoke(1.0, 1.0), Gone));
    test::SaveTestImage("particles_smoke_dissolve_without", Whole);
    test::SaveTestImage("particles_smoke_dissolve_half", Torn);
    const f64 WholeSmoke = test::MeanAbsoluteDifference(Whole, Empty);
    const f64 TornSmoke = test::MeanAbsoluteDifference(Torn, Empty);
    const f64 GoneSmoke = test::MeanAbsoluteDifference(Gone, Empty);
    UNSCOPED_INFO("smoke seen whole " << WholeSmoke << ", torn " << TornSmoke << ", gone " << GoneSmoke);
    CHECK(TornSmoke < WholeSmoke * 0.9);
    CHECK(TornSmoke > WholeSmoke * 0.1);
    CHECK(GoneSmoke < WholeSmoke * 0.02);
}

TEST_CASE("Particles: an aligned dissolve mask lies exactly over its sprite", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_aligned_mask");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(PreviewStageScene());
    // So bright that no part of what the mask leaves is near BrightCenter's threshold, where the stage's brighter upper
    // half would decide which pixels count.
    const core::Json Soft = {
        {"texture", "engine://particles/textures/soft_circle.png"},
        {"blend_mode", "Additive"},
        {"emissive_nits", 2000.0},
    };
    const auto SmallMask = [](bool Aligned) {
        return core::Json::MakeArray({{
            {"type", "Dissolve"},
            {"texture", "engine://lights/cookies/flashlight.png"},
            {"amount", 0.4},
            {"aligned", Aligned},
        }});
    };
    render::ImageRgba8 Whole{};
    if (!RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Soft), Whole)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping aligned dissolve test");
    }
    render::ImageRgba8 Aligned{};
    render::ImageRgba8 Shifted{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(SmallMask(true), Soft), Aligned));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(SmallMask(false), Soft), Shifted));
    test::SaveTestImage("particles_dissolve_aligned", Aligned);
    test::SaveTestImage("particles_dissolve_shifted", Shifted);
    const f32 AlignedOffset = glm::length(BrightCenter(Aligned) - BrightCenter(Whole));
    const f32 ShiftedOffset = glm::length(BrightCenter(Shifted) - BrightCenter(Whole));
    UNSCOPED_INFO("center moved by " << AlignedOffset << " px aligned, " << ShiftedOffset << " px shifted");
    CHECK(BrightPixelCount(Aligned, 120u, 0u) > 500u);
    CHECK(BrightPixelCount(Aligned, 120u, 0u) < BrightPixelCount(Whole, 120u, 0u));
    CHECK(AlignedOffset < 2.0f);
    CHECK(ShiftedOffset > AlignedOffset + 3.0f);
}

TEST_CASE("Particles: a flying spark leaves no line behind it", "[render][particles][antialiasing][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_spark");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(PreviewStageScene());
    // About 5 pixels a frame across the view. Temporal anti-aliasing remembers a thin line for 16 frames.
    const core::Json Spark = OneEmitterEffect(
        {{"burst_count", 1}, {"burst_interval_sec", 100.0}},
        core::Json::MakeArray({
            {{"type", "Lifetime"}, {"sec", 100.0}},
            {{"type", "Size"}, {"m", 0.005}},
            {{"type", "ConeVelocity"}, {"angle_deg", 90.0}, {"inner_angle_deg", 90.0}, {"speed_mps", 3.0}},
        }),
        core::Json::MakeArray(),
        {{"type", "Sprite"}, {"blend_mode", "Additive"}, {"emissive_nits", 500.0}, {"velocity_stretch_sec", 0.03}}
    );
    render::ImageRgba8 Image{};
    if (!RenderMaterialEffect(GameRoot.Path, Spark, Image)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping flying spark test");
    }
    test::SaveTestImage("particles_flying_spark", Image);
    const u32 Bright = BrightPixelCount(Image, 120u, 0u);
    CAPTURE(Bright);
    // The spark alone covers about 25 pixels, and 66 with the line that remembering it draws.
    CHECK(Bright >= 10u);
    CHECK(Bright <= 40u);
}

TEST_CASE(
    "Particles: dissolve eats a sprite with a glowing edge; UV scroll moves its texture",
    "[render][particles][gpu]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_material");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(PreviewStageScene());

    const auto Dissolve = [](f64 Amount) {
        return core::Json::MakeArray({{
            {"type", "Dissolve"},
            {"texture", "engine://particles/textures/noise_perlin.png"},
            {"amount", Amount},
            {"edge_width", 0.15},
            {"edge_color", {1.0, 0.4, 0.05}},
            {"edge_nits", 3000.0},
        }});
    };
    const core::Json Soft = {{"texture", "engine://particles/textures/soft_circle.png"}};
    render::ImageRgba8 Whole{};
    if (!RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Soft), Whole)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle material test");
    }
    render::ImageRgba8 Half{};
    render::ImageRgba8 Gone{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(Dissolve(0.5), Soft), Half));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(Dissolve(1.0), Soft), Gone));
    test::SaveTestImage("particles_dissolve_without", Whole);
    test::SaveTestImage("particles_dissolve_half", Half);
    const u32 WholeBright = BrightPixelCount(Whole, 120u, 0u);
    const u32 HalfBright = BrightPixelCount(Half, 120u, 0u);
    const u32 GoneBright = BrightPixelCount(Gone, 120u, 0u);
    UNSCOPED_INFO("bright pixels whole " << WholeBright << ", half " << HalfBright << ", gone " << GoneBright);
    CHECK(WholeBright > 2000u);
    CHECK(HalfBright < WholeBright);
    CHECK(GoneBright < WholeBright / 20u);
    UNSCOPED_INFO("orange edge pixels whole " << OrangePixelCount(Whole) << ", half " << OrangePixelCount(Half));
    CHECK(OrangePixelCount(Half) > OrangePixelCount(Whole) + 200u);

    const auto Flowing = [](f64 Speed) {
        return core::Json{
            {"texture", "engine://particles/textures/noise_voronoi.png"},
            {"uv_scroll", {0.0, Speed}},
            {"alpha_mask", "engine://particles/textures/soft_circle.png"},
        };
    };
    render::ImageRgba8 Still{};
    render::ImageRgba8 Scrolled{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Flowing(0.0)), Still));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Flowing(0.3)), Scrolled));
    test::SaveTestImage("particles_uv_scroll_without", Still);
    test::SaveTestImage("particles_uv_scroll_with", Scrolled);
    UNSCOPED_INFO("scroll difference " << test::MeanAbsoluteDifference(Still, Scrolled));
    CHECK(test::MeanAbsoluteDifference(Still, Scrolled) > 1e-3);
    CHECK(BrightPixelCount(Still, 60u, 0u) < BrightPixelCount(Whole, 60u, 0u) * 2u);

    core::Json Wobbly = Flowing(0.0);
    Wobbly["uv_distortion"] = {{"texture", "engine://particles/textures/noise_perlin.png"}, {"strength", 0.2}};
    render::ImageRgba8 Distorted{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Wobbly), Distorted));
    test::SaveTestImage("particles_uv_distortion_with", Distorted);
    UNSCOPED_INFO("distortion difference " << test::MeanAbsoluteDifference(Still, Distorted));
    CHECK(test::MeanAbsoluteDifference(Still, Distorted) > 1e-3);
}

TEST_CASE(
    "Particles: a Distortion sprite needs a refraction strength and stays an unlit sprite",
    "[render][particles][world]"
) {
    const auto WithRender = [](const core::Json& Render) {
        return OneEmitterEffect({{"rate_per_sec", 4.0}}, core::Json::MakeArray(), core::Json::MakeArray(), Render);
    };
    const particles::ParticleEffectDescription Parsed = ParseValid(WithRender(
        {{"type", "Sprite"},
         {"blend_mode", "Distortion"},
         {"refraction_strength", 0.02},
         {"texture", "engine://particles/textures/noise_perlin.png"}}
    ));
    CHECK(Parsed.Emitters.at(0).Render.BlendMode == particles::ParticleBlendMode::Distortion);
    CHECK(Parsed.Emitters.at(0).Render.RefractionStrength == Catch::Approx(0.02f));

    CHECK(ParseError(WithRender({{"type", "Sprite"}, {"blend_mode", "Distortion"}}))
              .starts_with("emitters[0].render.refraction_strength: is required"));
    CHECK(ParseError(WithRender({{"type", "Sprite"}, {"blend_mode", "Distortion"}, {"refraction_strength", 0.5}}))
              .starts_with("emitters[0].render.refraction_strength: expected more than 0 and at most 0.2"));
    CHECK(ParseError(WithRender({{"type", "Sprite"}, {"refraction_strength", 0.02}}))
              .starts_with(R"(emitters[0].render.refraction_strength: needs "blend_mode": "Distortion")"));
    CHECK(ParseError(WithRender({{"type", "Ribbon"}, {"blend_mode", "Distortion"}, {"refraction_strength", 0.02}}))
              .starts_with("emitters[0].render.blend_mode: Distortion applies to a Sprite only"));
    CHECK(ParseError(
              WithRender(
                  {{"type", "Sprite"}, {"blend_mode", "Distortion"}, {"lighting", "Lit"}, {"refraction_strength", 0.02}}
              )
    )
              .starts_with("emitters[0].render.lighting: a Distortion sprite bends the view behind it"));
}

namespace {

[[nodiscard]] core::Json SmokeSceneLitFromTheRight() {
    return {
        {"schema_version", 5},
        {"scene_name", "particle_material"},
        {"entities",
         core::Json::MakeArray({
             {{"name", "PreviewCamera"},
              {"components",
               {{"Camera", core::Json::MakeObject()},
                {"Exposure", {{"ev100", 5.5}}},
                {"Projection", {{"fov_y_deg", 24.0}}},
                {"Transform", {{"position", {0.0, 1.0, 3.0}}}}}}},
             {{"name", "Sun"},
              {"components",
               {{"DirectionalLight", {{"illuminance_lux", 400.0}}},
                {"Environment", {{"sky_luminance_nits", 1.0}}},
                {"Transform", {{"rotation", {0.0, 90.0, 0.0}}}}}}},
             {{"name", "Effect"},
              {"components",
               {{"ParticleEffect", {{"effect_path", "game://particles/material.particle.json"}}},
                {"Transform", {{"position", {0.0, 1.0, 0.0}}, {"rotation", {90.0, 0.0, 0.0}}}}}}},
         })},
    };
}

[[nodiscard]] core::Json SmokeSceneWithLampOnTheRightHalf() {
    core::Json Scene = SmokeSceneLitFromTheRight();
    Scene["entities"][1] = {
        {"name", "Lamp"},
        {"components",
         {{"Environment",
           {{"ground_color", {0.0, 0.0, 0.0}},
            {"sky_horizon_color", {0.0, 0.0, 0.0}},
            {"sky_zenith_color", {0.0, 0.0, 0.0}}}},
          {"SpotLight",
           {{"inner_cone_deg", 17.5}, {"intensity_lm", 20000.0}, {"outer_cone_deg", 18.4}, {"range_m", 8.0}}},
          {"Transform", {{"position", {1.0, 1.0, 3.0}}}}}}
    };
    return Scene;
}

[[nodiscard]] core::Json SmokePuffs(f64 Alpha, f64 SelfShadow) {
    return OneEmitterEffect(
        {{"rate_per_sec", 40.0}},
        core::Json::MakeArray({
            {{"type", "Lifetime"}, {"sec", 1.5}},
            {{"type", "Size"}, {"m", 1.5}},
            {{"type", "SpawnSphere"}, {"radius_m", 0.4}},
            {{"type", "Color"}, {"color", {0.8, 0.8, 0.8, Alpha}}},
        }),
        core::Json::MakeArray(),
        {{"type", "Sprite"},
         {"flipbook",
          {{"columns", 8}, {"rows", 8}, {"motion_texture", "engine://particles/textures/smoke_billow_8x8_motion.png"}}},
         {"six_way_light",
          {{"positive_texture", "engine://particles/textures/smoke_billow_8x8_positive.png"},
           {"negative_texture", "engine://particles/textures/smoke_billow_8x8_negative.png"},
           {"self_shadow", SelfShadow}}}}
    );
}

[[nodiscard]] f64 MeanGreen(const render::ImageRgba8& Image, u32 FirstColumn, u32 EndColumn) {
    f64 Sum = 0.0;
    for (u32 Row = 0; Row < Image.Height; ++Row) {
        for (u32 Column = FirstColumn; Column < EndColumn; ++Column) {
            Sum += Image.Pixels[(((static_cast<usize>(Row) * Image.Width) + Column) * 4u) + 1u];
        }
    }
    return Sum / (static_cast<f64>(EndColumn - FirstColumn) * Image.Height);
}

}  // namespace

TEST_CASE("Particles: six-way lit smoke is bright toward the light and shades itself", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_smoke");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(SmokeSceneLitFromTheRight());

    render::ImageRgba8 Shaded{};
    if (!RenderMaterialEffect(GameRoot.Path, SmokePuffs(1.0, 1.0), Shaded)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping six-way light test");
    }
    render::ImageRgba8 Unshaded{};
    render::ImageRgba8 Thin{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, SmokePuffs(1.0, 0.0), Unshaded));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, SmokePuffs(0.05, 0.0), Thin));
    test::SaveTestImage("particles_smoke_self_shadow_with", Shaded);
    test::SaveTestImage("particles_smoke_self_shadow_without", Unshaded);
    test::SaveTestImage("particles_smoke_thin", Thin);
    const u32 Middle = Shaded.Width / 2u;
    const f64 Left = MeanGreen(Shaded, 0u, Middle);
    const f64 Right = MeanGreen(Shaded, Middle, Shaded.Width);
    UNSCOPED_INFO("shaded left " << Left << ", right " << Right);
    CHECK(Right > Left * 1.3);
    const f64 ShadedMean = MeanGreen(Shaded, 0u, Shaded.Width);
    const f64 UnshadedMean = MeanGreen(Unshaded, 0u, Shaded.Width);
    const f64 ThinMean = MeanGreen(Thin, 0u, Shaded.Width);
    UNSCOPED_INFO("shaded " << ShadedMean << ", unshaded " << UnshadedMean << ", thin " << ThinMean);
    CHECK(ShadedMean < UnshadedMean * 0.9);
    CHECK(ThinMean < UnshadedMean * 0.8);

    core::Json CrossFaded = SmokePuffs(1.0, 1.0);
    CrossFaded["emitters"][0]["render"]["flipbook"] = {{"columns", 8}, {"rows", 8}};
    render::ImageRgba8 Faded{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, CrossFaded, Faded));
    UNSCOPED_INFO("motion difference " << test::MeanAbsoluteDifference(Shaded, Faded));
    CHECK(test::MeanAbsoluteDifference(Shaded, Faded) > 1e-4);
}

TEST_CASE("Particles: six-way lit smoke is shaded by the effect's other emitters", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_smoke_emitters");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(SmokeSceneLitFromTheRight());

    const auto OnePuffPerEmitter = [](bool ShadesEffect) {
        core::Json Effect = SmokePuffs(1.0, 1.0);
        Effect["emitters"][0]["render"]["six_way_light"]["shades_effect"] = ShadesEffect;
        // The view is taken after 40 frames, when each emitter has made one puff.
        Effect["emitters"][0]["spawn"]["rate_per_sec"] = 2.5;
        const core::Json Puff = Effect["emitters"][0];
        for (u32 Index = 1; Index < 12u; ++Index) {
            Effect["emitters"].PushBack(Puff);
            Effect["emitters"][Index]["name"] = "puff_" + std::to_string(Index);
        }
        return Effect;
    };
    render::ImageRgba8 Shaded{};
    if (!RenderMaterialEffect(GameRoot.Path, OnePuffPerEmitter(true), Shaded)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping smoke shade between emitters test");
    }
    render::ImageRgba8 Unshaded{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, OnePuffPerEmitter(false), Unshaded));
    test::SaveTestImage("particles_smoke_emitters_shaded", Shaded);
    test::SaveTestImage("particles_smoke_emitters_unshaded", Unshaded);
    const f64 ShadedMean = MeanGreen(Shaded, 0u, Shaded.Width);
    const f64 UnshadedMean = MeanGreen(Unshaded, 0u, Unshaded.Width);
    UNSCOPED_INFO("shaded " << ShadedMean << ", unshaded " << UnshadedMean);
    CHECK(ShadedMean < UnshadedMean * 0.9);
}

TEST_CASE("Particles: the edge of a lamp crosses a six-way lit puff", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_smoke_edge");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(SmokeSceneWithLampOnTheRightHalf());

    core::Json Puffs = SmokePuffs(0.3, 0.0);
    Puffs["emitters"][0]["init"][2]["radius_m"] = 0.01;
    render::ImageRgba8 Image{};
    if (!RenderMaterialEffect(GameRoot.Path, Puffs, Image)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping six-way light edge test");
    }
    test::SaveTestImage("particles_smoke_lamp_edge", Image);
    const u32 Middle = Image.Width / 2u;
    const f64 Left = MeanGreen(Image, 0u, Middle);
    const f64 Right = MeanGreen(Image, Middle, Image.Width);
    UNSCOPED_INFO("lamp edge left " << Left << ", right " << Right);
    CHECK(Right > Left * 1.5);
}

TEST_CASE("Particles: a Distortion sprite bends the view behind it and adds no light", "[render][particles][gpu]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_refraction");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    const auto WriteScene = [&GameRoot](const core::Json& Scene) {
        std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
            << plana::core::ToCanonicalJsonText(Scene);
    };
    const core::Json Haze = {
        {"blend_mode", "Distortion"},
        {"refraction_strength", 0.03},
        {"texture", "engine://particles/textures/noise_perlin.png"},
        {"alpha_mask", "engine://particles/textures/soft_circle.png"},
    };
    const core::Json Nothing = {
        {"blend_mode", "Distortion"},
        {"refraction_strength", 0.03},
        {"texture", "engine://particles/textures/noise_perlin.png"},
    };

    WriteScene(PreviewStageSceneWithBackdrop());
    render::ImageRgba8 Plain{};
    core::Json Hidden = MaterialSprite(core::Json::MakeArray(), Nothing);
    Hidden["emitters"][0]["init"].PushBack({{"type", "Color"}, {"color", {1.0, 1.0, 1.0, 0.0}}});
    if (!RenderMaterialEffect(GameRoot.Path, Hidden, Plain)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle refraction test");
    }
    render::ImageRgba8 Bent{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Haze), Bent));
    test::SaveTestImage("particles_refraction_without", Plain);
    test::SaveTestImage("particles_refraction_with", Bent);
    UNSCOPED_INFO("refraction difference " << test::MeanAbsoluteDifference(Plain, Bent));
    CHECK(test::MeanAbsoluteDifference(Plain, Bent) > 1e-3);

    WriteScene(PreviewStageScene());
    render::ImageRgba8 Empty{};
    render::ImageRgba8 OverEmpty{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, Hidden, Empty));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Haze), OverEmpty));
    UNSCOPED_INFO("difference over a flat view " << test::MeanAbsoluteDifference(Empty, OverEmpty));
    CHECK(test::MeanAbsoluteDifference(Empty, OverEmpty) < 2e-4);
}

TEST_CASE("Particles: living particles stay when new emitters need more room", "[render][particles][gpu]") {
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 160;
    Config.Height = 120;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle growth test");
    }
    render::RenderScene Scene{};
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    const auto RenderFrames = [&](const std::vector<render::RenderParticleEmitter>& Emitters, u32 SpawnedByLast) {
        Scene.ParticleEmitters = Emitters;
        for (u32 Frame = 0; Frame < 5u; ++Frame) {
            Scene.ParticleSteps = {render::RenderParticleStep{.DeltaSec = TickSec}};
            if (Frame == 0u && SpawnedByLast > 0u) {
                Scene.ParticleSteps = {StepSpawning({Emitters.back()}, SpawnedByLast)};
            }
            ++Scene.ParticleFrame;
            TargetRenderer.SetRenderScene(Scene);
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
    };
    const auto LiveOf = [&](u64 Key) {
        const auto& Counts = TargetRenderer.GetParticleLiveCounts();
        const auto Found = std::ranges::find(Counts, Key, &render::RenderParticleLiveCount::Key);
        return Found != Counts.end() ? Found->Live : 0u;
    };
    const auto Emitter = [](u64 Key, u32 MaxParticles) {
        render::RenderParticleEmitter Sprite = TestSprite(Key);
        Sprite.MaxParticles = MaxParticles;
        return Sprite;
    };

    std::vector<render::RenderParticleEmitter> Emitters;
    for (u64 Key = 1; Key <= 4u; ++Key) {
        Emitters.push_back(Emitter(Key, 10000u));
        RenderFrames(Emitters, 100u);
        for (u64 Living = 1; Living <= Key; ++Living) {
            INFO("emitter " << Living << " of " << Key);
            CHECK(LiveOf(Living) == 100u);
        }
    }

    // Enough slots are free on both sides of the one that stays, but not in one piece.
    const render::RenderParticleEmitter Left = Emitter(10u, 60000u);
    const render::RenderParticleEmitter Middle = Emitter(11u, 64u);
    const render::RenderParticleEmitter Right = Emitter(12u, 60000u);
    RenderFrames({Left, Right, Middle}, 7u);
    RenderFrames({Middle}, 0u);
    RenderFrames({Middle, Emitter(13u, 100000u)}, 5u);
    CHECK(LiveOf(11u) == 7u);
    CHECK(LiveOf(13u) == 5u);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE("Particles: a hollow cone, an emission texture and a light read their values", "[render][particles][world]") {
    const auto WithInitializersAndRender = [](const core::Json& Module, const core::Json& Render) {
        return OneEmitterEffect({{"burst_count", 1}}, core::Json::MakeArray({Module}), core::Json::MakeArray(), Render);
    };
    const core::Json Ring = {
        {"type", "ConeVelocity"},
        {"angle_deg", 90.0},
        {"inner_angle_deg", 80.0},
        {"speed_mps", 4.0},
    };
    const core::Json Fireball = {
        {"type", "Sprite"},
        {"texture", "engine://particles/textures/smoke_puff_4x4.png"},
        {"emission_texture", "engine://particles/textures/explosion_4x4.png"},
    };
    const particles::ParticleEffectDescription Parsed = ParseValid(WithInitializersAndRender(Ring, Fireball));
    CHECK(Parsed.Emitters[0].ConeVelocity.InnerAngleDeg.Value == Catch::Approx(80.0f));
    CHECK(Parsed.Emitters[0].Render.EmissionTexture.GetPath() == "engine://particles/textures/explosion_4x4.png");

    core::Json NoTexture = Fireball;
    NoTexture.Erase("texture");
    CHECK(ParseError(WithInitializersAndRender(Ring, NoTexture))
              .starts_with(R"(emitters[0].render.emission_texture: needs a "texture")"));

    const core::Json Lifetime = {{"type", "Lifetime"}, {"sec", 0.5}};
    const core::Json Light = {{"type", "Light"}, {"intensity_lm", 5000.0}, {"range_m", 12.0}};
    const particles::ParticleEffectDescription Lit = ParseValid(WithInitializersAndRender(Lifetime, Light));
    CHECK(Lit.Emitters[0].Render.IntensityLm == Catch::Approx(5000.0f));
    CHECK(Lit.Emitters[0].Render.RangeM == Catch::Approx(12.0f));
    CHECK_FALSE(Lit.Emitters[0].Render.CastShadows);
    CHECK(ParseError(WithInitializersAndRender(Ring, Light)).starts_with("emitters[0].init[0]"));
}

TEST_CASE("Particles: a hollow cone leaves its middle empty", "[render][particles][gpu]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping hollow cone test");
    }
    render::RenderParticleEmitter Dust = TestSprite(60u);
    Dust.MaxParticles = 128u;
    Dust.Lit = false;
    Dust.EmissiveScale = 8.0f;
    Dust.SizeM = core::Vec2{0.05f, 0.05f};
    Dust.SpeedMps = core::Vec2{2.0f, 2.0f};
    Dust.ConeHalfAngleRadians = glm::radians(90.0f);
    const LitRows Full = FindLitRows(RenderBurst(TargetRenderer, Dust, 20u, false));
    Dust.Key = 61u;
    Dust.ConeInnerHalfAngleRadians = glm::radians(85.0f);
    const render::ImageRgba8 Image = RenderBurst(TargetRenderer, Dust, 20u, false);
    test::SaveTestImage("particles_hollow_cone", Image);
    const LitRows Ring = FindLitRows(Image);

    REQUIRE(Ring.Bottom > Ring.Top);
    CHECK(Ring.Bottom - Ring.Top < (Full.Bottom - Full.Top) / 2u);
    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
}

TEST_CASE(
    "Particles: an emission texture lights only its own parts; a Light emitter lights what is around it",
    "[render][particles][gpu]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_particle_emission");
    std::filesystem::create_directories(GameRoot.Path / "particles");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "scenes" / "particle_material.scene.json")
        << plana::core::ToCanonicalJsonText(PreviewStageScene());

    const core::Json Glowing = {
        {"blend_mode", "Additive"},
        {"texture", "engine://particles/textures/soft_circle.png"},
        {"emissive_nits", 3000.0},
    };
    render::ImageRgba8 AllGlows{};
    if (!RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), Glowing), AllGlows)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping particle emission test");
    }
    core::Json RingGlowing = Glowing;
    RingGlowing["emission_texture"] = "engine://particles/textures/ring.png";
    render::ImageRgba8 RingGlows{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, MaterialSprite(core::Json::MakeArray(), RingGlowing), RingGlows));
    test::SaveTestImage("particles_emission_without", AllGlows);
    test::SaveTestImage("particles_emission_with", RingGlows);
    const u32 AllBright = BrightPixelCount(AllGlows, 200u, 0u);
    const u32 RingBright = BrightPixelCount(RingGlows, 200u, 0u);
    UNSCOPED_INFO("bright pixels all " << AllBright << ", ring " << RingBright);
    CHECK(RingBright > 100u);
    CHECK(RingBright < AllBright);

    const auto Lamp = [](f64 IntensityLm) {
        return OneEmitterEffect(
            {{"rate_per_sec", 2.0}},
            core::Json::MakeArray({
                {{"type", "Lifetime"}, {"sec", 1000.0}},
                {{"type", "Color"}, {"color", {1.0, 0.4, 0.1, 1.0}}},
            }),
            core::Json::MakeArray(),
            {{"type", "Light"}, {"intensity_lm", IntensityLm}, {"range_m", 10.0}}
        );
    };
    render::ImageRgba8 Dark{};
    render::ImageRgba8 Lit{};
    REQUIRE(RenderMaterialEffect(GameRoot.Path, Lamp(0.0), Dark));
    REQUIRE(RenderMaterialEffect(GameRoot.Path, Lamp(200000.0), Lit));
    test::SaveTestImage("particles_light_without", Dark);
    test::SaveTestImage("particles_light_with", Lit);
    CHECK(test::MeanAbsoluteDifference(Dark, Lit) > 1e-3);
}
