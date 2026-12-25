#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render/SkyAtmosphere.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr f32 SunLuxAboveTheAir = 128000.0f;

void TurnSun(runtime::Runtime& Engine, world::EntityId Sun, f32 ElevationDeg) {
    // The light shines along -Z, so a sun ahead of the camera shines back at it.
    Engine.GetWorld().AddOrReplace<world::TransformComponent>(
        Sun,
        world::TransformComponent{.Rotation = core::QuatFromPitchYawRollDeg({-ElevationDeg, 180.0f, 0.0f})}
    );
}

// A camera that looks at the horizon under the sun, with a matte ball in front of it.
world::EntityId SpawnView(runtime::Runtime& Engine, bool HasAtmosphere, f32 Ev100, f32 SunElevationDeg) {
    world::World& SimWorld = Engine.GetWorld();
    const world::EntityId Camera = SimWorld.Spawn("Camera");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Camera,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 2.0, 0.0}}
    );
    SimWorld.AddOrReplace<world::CameraComponent>(Camera).Order = 100;
    SimWorld.AddOrReplace<world::ProjectionComponent>(Camera);
    SimWorld.AddOrReplace<world::ExposureComponent>(Camera).Ev100 = Ev100;
    const world::EntityId Ball = SimWorld.Spawn("Ball");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Ball,
        world::TransformComponent{.Position = core::WorldPosition64{1.2, 1.0, -4.0}}
    );
    SimWorld.AddOrReplace<world::MeshComponent>(Ball).MeshAssetPath = core::MeshPath{"engine://primitives/sphere"};
    const world::EntityId Sun = SimWorld.Spawn("SunAndSky");
    SimWorld.AddOrReplace<world::TransformComponent>(Sun);
    SimWorld.AddOrReplace<world::DirectionalLightComponent>(Sun).IlluminanceLux = SunLuxAboveTheAir;
    SimWorld.AddOrReplace<world::EnvironmentComponent>(Sun);
    if (HasAtmosphere) {
        SimWorld.AddOrReplace<render_extract::SkyAtmosphereComponent>(Sun);
    }
    TurnSun(Engine, Sun, SunElevationDeg);
    return Sun;
}

void StepFrame(runtime::Runtime& Engine) {
    REQUIRE(Engine.StepFrames(1) == 1ULL);
}

render::ImageRgba8 DrawFrame(runtime::Runtime& Engine) {
    StepFrame(Engine);
    render::ImageRgba8 Image{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
    return Image;
}

std::array<i32, 3> PixelAt(const render::ImageRgba8& Image, u32 X, u32 Y) {
    const usize Offset = (static_cast<usize>(Y) * Image.Width + X) * 4u;
    return {Image.Pixels[Offset], Image.Pixels[Offset + 1u], Image.Pixels[Offset + 2u]};
}

u64 InspectCount(const runtime::Runtime& Engine, const char* Name) {
    const render::Renderer* TargetRenderer = Engine.TryGetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    return test::ValueOf(TargetRenderer->Inspect()[Name].AsU64());
}

bool StartEngine(runtime::Runtime& Engine, const std::string& Name) {
    if (!Engine.Initialize(test::MakeGpuSceneConfig(Name, ""))) {
        return false;
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "None"}, {"auto_exposure_enabled", false}}));
    return true;
}

}  // namespace

TEST_CASE("The air dims and reddens the light of a low sun and hides a sun below the horizon", "[render][sky]") {
    const render::RenderSkyAtmosphereSettings Air{};
    const f32 RadiusKm = render::RadiusKmAt(Air, 2.0);
    const auto LightAt = [&](f32 ElevationDeg) {
        return render::LightThroughAtmosphere(Air.HazeScale, RadiusKm, std::sin(glm::radians(ElevationDeg)));
    };
    // Integrated offline with 2000 steps.
    struct Reference {
        f32 ElevationDeg;
        core::Vec3 Share;
    };
    constexpr std::array<Reference, 3> References{{
        {.ElevationDeg = 90.0f, .Share = {0.9048f, 0.8674f, 0.7668f}},
        {.ElevationDeg = 10.0f, .Share = {0.5818f, 0.4586f, 0.2289f}},
        {.ElevationDeg = 2.0f, .Share = {0.1997f, 0.0840f, 0.0068f}},
    }};
    for (const Reference& Expected : References) {
        const core::Vec3 Share = LightAt(Expected.ElevationDeg);
        INFO("sun at " << Expected.ElevationDeg);
        CHECK(Share.x == Catch::Approx(Expected.Share.x).margin(0.004));
        CHECK(Share.y == Catch::Approx(Expected.Share.y).margin(0.004));
        CHECK(Share.z == Catch::Approx(Expected.Share.z).margin(0.004));
    }
    CHECK(LightAt(-2.0f) == core::Vec3{0.0f});
    // The disc sets bit by bit.
    f32 Previous = LightAt(0.5f).x;
    for (f32 ElevationDeg = 0.45f; ElevationDeg > -0.6f; ElevationDeg -= 0.05f) {
        const f32 Now = LightAt(ElevationDeg).x;
        CHECK(Now <= Previous);
        CHECK(Previous - Now < 0.02f);
        Previous = Now;
    }
}

TEST_CASE("A sky with an atmosphere is blue at noon, red at sunset and dark at night", "[render][sky]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    if (!StartEngine(Engine, "plana-sky-atmosphere")) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping sky atmosphere test");
    }
    const world::EntityId Sun = SpawnView(Engine, true, 14.0f, 60.0f);
    const render::ImageRgba8 Noon = DrawFrame(Engine);
    test::SaveTestImage("sky_atmosphere_noon", Noon);
    const u32 CenterX = Noon.Width / 2u;
    const std::array<i32, 3> High = PixelAt(Noon, CenterX, 2);
    CHECK(High[2] > High[0] + 40);
    CHECK(High[2] > High[1] + 15);
    const std::array<i32, 3> Low = PixelAt(Noon, CenterX, Noon.Height * 9u / 20u);
    CHECK(Low[0] > High[0] + 20);

    Engine.GetWorld().Get<world::ExposureComponent>(Engine.GetWorld().Find<world::ExposureComponent>()).Ev100 = 11.0f;
    TurnSun(Engine, Sun, 1.0f);
    render::ImageRgba8 Sunset{};
    for (u32 Frame = 0; Frame < 20u; ++Frame) {
        Sunset = DrawFrame(Engine);
    }
    test::SaveTestImage("sky_atmosphere_sunset", Sunset);
    const std::array<i32, 3> Glow = PixelAt(Sunset, CenterX / 2u, Sunset.Height * 9u / 20u);
    INFO("glow " << Glow[0] << " " << Glow[1] << " " << Glow[2]);
    CHECK(Glow[0] > Glow[2] + 30);

    TurnSun(Engine, Sun, -20.0f);
    render::ImageRgba8 Night{};
    for (u32 Frame = 0; Frame < 20u; ++Frame) {
        Night = DrawFrame(Engine);
    }
    CHECK(PixelAt(Night, CenterX, 2) == std::array<i32, 3>{0, 0, 0});
    Engine.Shutdown();
}

TEST_CASE("The light of a sky follows a moving sun and ends where a fresh start does", "[render][sky]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    constexpr f32 StartDeg = 30.0f;
    constexpr f32 StepDeg = -0.5f;
    constexpr u32 MovingFrames = 28;
    for (const bool HasAtmosphere : {false, true}) {
        INFO("atmosphere " << HasAtmosphere);
        runtime::Runtime Engine;
        if (!StartEngine(Engine, "plana-sky-moving-sun")) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping moving sun test");
        }
        const world::EntityId Sun = SpawnView(Engine, HasAtmosphere, 14.0f, StartDeg);
        const render::ImageRgba8 Before = DrawFrame(Engine);
        const u64 RefreshesAtStart = InspectCount(Engine, "sky_light_refreshes");
        const u64 FramesAtStart = InspectCount(Engine, "rendered_frames");
        for (u32 Frame = 1; Frame <= MovingFrames; ++Frame) {
            TurnSun(Engine, Sun, StartDeg + StepDeg * static_cast<f32>(Frame));
            StepFrame(Engine);
        }
        // A sun that never stands still must not keep a refresh from finishing, nor cause one per frame.
        constexpr u64 FramesPerRefresh = 7;
        const u64 Refreshes = InspectCount(Engine, "sky_light_refreshes") - RefreshesAtStart;
        const u64 Frames = InspectCount(Engine, "rendered_frames") - FramesAtStart;
        CHECK(Refreshes + 1u >= Frames / FramesPerRefresh);
        CHECK(Refreshes <= Frames / FramesPerRefresh);
        render::ImageRgba8 Settled{};
        for (u32 Frame = 0; Frame < 20u; ++Frame) {
            Settled = DrawFrame(Engine);
        }
        const u64 WhenSettled = InspectCount(Engine, "sky_light_refreshes");
        StepFrame(Engine);
        CHECK(InspectCount(Engine, "sky_light_refreshes") == WhenSettled);
        Engine.Shutdown();

        runtime::Runtime Fresh;
        REQUIRE(StartEngine(Fresh, "plana-sky-still-sun"));
        SpawnView(Fresh, HasAtmosphere, 14.0f, StartDeg + StepDeg * static_cast<f32>(MovingFrames));
        const render::ImageRgba8 Expected = DrawFrame(Fresh);
        CHECK(test::MeanAbsoluteDifference(Settled, Expected) < 0.0005);
        CHECK(test::MeanAbsoluteDifference(Before, Expected) > 0.005);
        Fresh.Shutdown();
    }
}

TEST_CASE("Clouds cover a part of the sky and move with the wind", "[render][sky]") {
    runtime::Runtime Engine;
    if (!StartEngine(Engine, "plana-sky-clouds")) {
        PLANA_TEST_GPU_UNAVAILABLE("offscreen rendering unavailable");
    }
    const world::EntityId Sun = SpawnView(Engine, true, 14.0f, 60.0f);
    const render::ImageRgba8 Clear = DrawFrame(Engine);
    const auto DrawWithClouds = [&](core::Vec2 WindMps) {
        Engine.GetWorld().AddOrReplace<render_extract::SkyAtmosphereComponent>(
            Sun,
            render_extract::SkyAtmosphereComponent{.CloudCoverRatio = 0.5f, .CloudWindMps = WindMps}
        );
        for (u32 Frame = 0; Frame < 10u; ++Frame) {
            StepFrame(Engine);
        }
        return DrawFrame(Engine);
    };
    const render::ImageRgba8 Still = DrawWithClouds({0.0f, 0.0f});
    test::SaveTestImage("sky_atmosphere_clouds", Still);
    // Rows above the horizon only.
    const u32 SkyRows = Still.Height * 2u / 5u;
    u32 Covered = 0;
    for (u32 Y = 0; Y < SkyRows; ++Y) {
        for (u32 X = 0; X < Still.Width; ++X) {
            Covered += PixelAt(Still, X, Y)[0] > PixelAt(Clear, X, Y)[0] + 20 ? 1u : 0u;
        }
    }
    const f32 Share = static_cast<f32>(Covered) / static_cast<f32>(SkyRows * Still.Width);
    INFO("covered share of the sky " << Share);
    CHECK(Share > 0.1f);
    CHECK(Share < 0.9f);
    CHECK(test::MeanAbsoluteDifference(DrawFrame(Engine), Still) < 0.0005);
    CHECK(test::MeanAbsoluteDifference(DrawWithClouds({3000.0f, 0.0f}), Still) > 0.005);
    Engine.Shutdown();
}
