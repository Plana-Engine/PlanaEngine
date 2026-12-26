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
#include "plana/weather/WeatherComponents.h"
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
    for (i32 Step = 9; Step > -12; --Step) {
        const f32 Now = LightAt(0.05f * static_cast<f32>(Step)).x;
        CHECK(Now <= Previous);
        CHECK(Previous - Now < 0.02f);
        Previous = Now;
    }
}

TEST_CASE("The colors of a painted sky blend with the height of the sun", "[render][sky]") {
    render_extract::SkyColorsComponent Colors;
    CHECK(Colors.AtSunHeight(core::Degrees{12.0f}) == render::RenderSkyColorFactors{});
    Colors.HighSun.ZenithFactor = {1.0f, 1.0f, 3.0f};
    Colors.LowSun.ZenithFactor = {2.0f, 1.0f, 1.0f};
    Colors.SetSun.ZenithFactor = {1.0f, 0.5f, 1.0f};
    const auto ZenithAt = [&Colors](f32 ElevationDeg) {
        return Colors.AtSunHeight(core::Degrees{ElevationDeg}).ZenithFactor;
    };
    CHECK(ZenithAt(90.0f) == Colors.HighSun.ZenithFactor);
    CHECK(ZenithAt(3.0f) == Colors.LowSun.ZenithFactor);
    CHECK(ZenithAt(-40.0f) == Colors.SetSun.ZenithFactor);
    core::Vec3 Previous = ZenithAt(-10.0f);
    for (i32 Step = -99; Step < 350; ++Step) {
        const core::Vec3 Now = ZenithAt(0.1f * static_cast<f32>(Step));
        CHECK(glm::length(Now - Previous) < 0.05f);
        Previous = Now;
    }
}

TEST_CASE("A painted sky keeps its natural colors at 1 and turns blue with a blue factor", "[render][sky]") {
    runtime::Runtime Engine;
    if (!StartEngine(Engine, "plana-sky-colors")) {
        PLANA_TEST_GPU_UNAVAILABLE("offscreen rendering unavailable");
    }
    const world::EntityId Sun = SpawnView(Engine, true, 14.0f, 60.0f);
    const render::ImageRgba8 Natural = DrawFrame(Engine);
    const auto DrawWith = [&](const render_extract::SkyColorsComponent& Colors) {
        Engine.GetWorld().AddOrReplace<render_extract::SkyColorsComponent>(Sun, Colors);
        for (u32 Frame = 0; Frame < 10u; ++Frame) {
            StepFrame(Engine);
        }
        return DrawFrame(Engine);
    };
    CHECK(test::MeanAbsoluteDifference(DrawWith({}), Natural) < 0.0005);
    render_extract::SkyColorsComponent Blue;
    Blue.HighSun.ZenithFactor = {0.5f, 0.7f, 1.0f};
    Blue.HighSun.HorizonFactor = {0.5f, 0.7f, 1.0f};
    const render::ImageRgba8 Painted = DrawWith(Blue);
    const std::array<i32, 3> Before = PixelAt(Natural, Natural.Width / 2u, 8u);
    const std::array<i32, 3> After = PixelAt(Painted, Painted.Width / 2u, 8u);
    CHECK(After[0] < Before[0] - 10);
    CHECK(After[2] - After[0] > Before[2] - Before[0]);
    Engine.Shutdown();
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

TEST_CASE("Weather draws single clouds in a sky with an atmosphere, and none on a cloudless day", "[render][sky]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const auto DrawSky = [](const char* Name, std::optional<f32> Cover) {
        render::ImageRgba8 Image{};
        runtime::Runtime Engine;
        if (!StartEngine(Engine, Name)) {
            return Image;
        }
        const world::EntityId Sun = SpawnView(Engine, true, 14.0f, 60.0f);
        if (Cover) {
            REQUIRE(Engine.PatchTuning("weather", core::Json{{"clear", core::Json{{"cloud_cover_ratio", *Cover}}}}));
            Engine.GetWorld().AddOrReplace<weather::WeatherComponent>(Sun).Kind = weather::WeatherKind::Clear;
        }
        Image = DrawFrame(Engine);
        Engine.Shutdown();
        return Image;
    };
    const render::ImageRgba8 NoWeather = DrawSky("plana-sky-no-weather", std::nullopt);
    if (NoWeather.Pixels.empty()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping cloud test");
    }
    CHECK(DrawSky("plana-sky-cloudless", 0.0f).Pixels == NoWeather.Pixels);

    const render::ImageRgba8 Cloudy = DrawSky("plana-sky-clouds", 0.5f);
    test::SaveTestImage("sky_atmosphere_clouds", Cloudy);
    // Clouds are whiter than the blue behind them. The horizon and the ball stay out of the count.
    const u32 SkyRows = Cloudy.Height * 2u / 5u;
    u32 Whiter = 0;
    for (u32 Y = 0; Y < SkyRows; ++Y) {
        for (u32 X = 0; X < Cloudy.Width; ++X) {
            Whiter += PixelAt(Cloudy, X, Y)[0] > PixelAt(NoWeather, X, Y)[0] + 30 ? 1u : 0u;
        }
    }
    const f32 Share = static_cast<f32>(Whiter) / static_cast<f32>(SkyRows * Cloudy.Width);
    INFO("share of the sky that is whiter: " << Share);
    CHECK(Share > 0.1f);
    CHECK(Share < 0.9f);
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

TEST_CASE("The light of a sky follows a sun that jumps in the same frame", "[render][sky]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    constexpr f32 NoonDeg = 60.0f;
    constexpr f32 EveningDeg = 5.0f;
    for (const bool HasAtmosphere : {false, true}) {
        INFO("atmosphere " << HasAtmosphere);
        runtime::Runtime Engine;
        if (!StartEngine(Engine, "plana-sky-jumping-sun")) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping jumping sun test");
        }
        const world::EntityId Sun = SpawnView(Engine, HasAtmosphere, 14.0f, NoonDeg);
        const render::ImageRgba8 Noon = DrawFrame(Engine);
        TurnSun(Engine, Sun, EveningDeg);
        const render::ImageRgba8 Evening = DrawFrame(Engine);
        Engine.Shutdown();

        runtime::Runtime Fresh;
        REQUIRE(StartEngine(Fresh, "plana-sky-evening"));
        SpawnView(Fresh, HasAtmosphere, 14.0f, EveningDeg);
        const render::ImageRgba8 Expected = DrawFrame(Fresh);
        CHECK(test::MeanAbsoluteDifference(Evening, Expected) < 0.0005);
        CHECK(test::MeanAbsoluteDifference(Noon, Expected) > 0.005);
        Fresh.Shutdown();
    }
}
