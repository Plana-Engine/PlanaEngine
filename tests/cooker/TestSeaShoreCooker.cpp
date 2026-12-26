#if defined(PLANA_HAS_COOKER)

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestTerrainModel.h"
#include "plana/asset/SeaShoreMap.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/SeaShoreCooker.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Math.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/Runtime.h"
#include "plana/water/SeaWaves.h"
#include "plana/water/ShoreWaves.h"
#include "plana/water/Water.h"
#include "plana/water/WaterComponents.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr f32 BeachSlope = 0.05f;

void AddQuad(
    std::vector<core::Vec3>& Triangles,
    const core::Vec3& A,
    const core::Vec3& B,
    const core::Vec3& C,
    const core::Vec3& D
) {
    Triangles.insert(Triangles.end(), {A, B, C, A, C, D});
}

// Falls toward +z and meets a sea of height 0 at z = 0.
std::vector<core::Vec3> MakeBeach() {
    std::vector<core::Vec3> Triangles;
    AddQuad(
        Triangles,
        core::Vec3{0.0f, 20.0f * BeachSlope, -20.0f},
        core::Vec3{0.0f, -180.0f * BeachSlope, 180.0f},
        core::Vec3{60.0f, -180.0f * BeachSlope, 180.0f},
        core::Vec3{60.0f, 20.0f * BeachSlope, -20.0f}
    );
    return Triangles;
}

asset::SeaShoreMap Bake(const std::vector<core::Vec3>& Triangles) {
    core::JobSystem Jobs;
    Jobs.Initialize();
    const cooker::SeaShoreDescription Description{
        .Terrain = "game://models/beach.gltf",
        .CellSizeM = 0.5f,
        .HighestLevelM = 0.5f
    };
    core::Result<asset::SeaShoreMap> Map = cooker::BakeSeaShore(Description, Triangles, Jobs);
    REQUIRE(Map);
    return std::move(*Map);
}

asset::SeaShoreSample SampleAt(const asset::SeaShoreMap& Map, const core::Vec2& PlaceM, f32 SeaLevelM = 0.0f) {
    const std::optional<asset::SeaShoreSample> Sample = asset::SampleSeaShore(Map, PlaceM, SeaLevelM);
    REQUIRE(Sample.has_value());
    return Sample.value_or(asset::SeaShoreSample{});
}

}  // namespace

TEST_CASE("Baked waves take as long to a beach as long waves in water that gets shallower", "[water][cooker]") {
    const asset::SeaShoreMap Map = Bake(MakeBeach());
    CHECK(Map.Header.LevelCount == 2u);
    const auto ToShoreSec = [](f32 DepthM) {
        return 2.0f * std::sqrt(DepthM / 9.81f) / BeachSlope;
    };
    // Counted from a place in the water, because the last centimeters of depth are finer than the cells.
    constexpr f32 NearShoreZ = 3.0f;
    const f32 NearShoreSec = SampleAt(Map, {30.0f, NearShoreZ}).Arrival.TimeSec;
    for (const f32 Z : {6.0f, 20.0f, 60.0f, 120.0f}) {
        const asset::SeaShoreSample Sample = SampleAt(Map, {30.0f, Z});
        CAPTURE(Z);
        CHECK(Sample.GroundHeightM == Catch::Approx(-BeachSlope * Z).margin(0.001));
        const f32 ExpectedSec = ToShoreSec(BeachSlope * Z) - ToShoreSec(BeachSlope * NearShoreZ);
        CHECK(NearShoreSec - Sample.Arrival.TimeSec == Catch::Approx(ExpectedSec).margin(0.6));
        CHECK(Sample.Arrival.TravelX == Catch::Approx(0.0).margin(0.01));
        CHECK(Sample.Arrival.TravelZ == Catch::Approx(-1.0).margin(0.01));
        CHECK(Sample.Arrival.BeachSlope == Catch::Approx(BeachSlope).margin(0.002));
    }
    // Dry sand waits for the wave that ends at the shore below it.
    CHECK(SampleAt(Map, {30.0f, -8.0f}).Arrival.TimeSec == Catch::Approx(0.0).margin(0.6));
    // With the tide half a meter higher the shore is 10 m farther up.
    const f32 LaterSec =
        SampleAt(Map, {30.0f, -9.0f}, 0.5f).Arrival.TimeSec - SampleAt(Map, {30.0f, 60.0f}, 0.5f).Arrival.TimeSec;
    CHECK(LaterSec == Catch::Approx(ToShoreSec(3.5f) - ToShoreSec(0.05f)).margin(0.6));
}

TEST_CASE("Waves turn around a cape and get weak behind it", "[water][cooker]") {
    std::vector<core::Vec3> Triangles = MakeBeach();
    AddQuad(
        Triangles,
        core::Vec3{0.0f, 2.0f, 40.0f},
        core::Vec3{0.0f, 2.0f, 44.0f},
        core::Vec3{40.0f, 2.0f, 44.0f},
        core::Vec3{40.0f, 2.0f, 40.0f}
    );
    const asset::SeaShoreMap Map = Bake(Triangles);
    const asset::SeaShoreArrival Behind = SampleAt(Map, {5.0f, 39.0f}).Arrival;
    const asset::SeaShoreArrival Beside = SampleAt(Map, {55.0f, 39.0f}).Arrival;
    CHECK(Behind.TimeSec > Beside.TimeSec + 3.0f);
    CHECK(Behind.TravelX < 0.0f);
    CHECK(glm::length(core::Vec2{Behind.TravelX, Behind.TravelZ}) < 0.5f);
    CHECK(glm::length(core::Vec2{Beside.TravelX, Beside.TravelZ}) > 0.9f);
}

TEST_CASE("A terrain no wave gets to is refused", "[water][cooker]") {
    core::JobSystem Jobs;
    Jobs.Initialize();
    cooker::SeaShoreDescription Description{.Terrain = "game://models/beach.gltf", .CellSizeM = 0.5f};
    Description.WaveDirectionXz = {0.0f, 1.0f};
    CHECK_FALSE(cooker::BakeSeaShore(Description, MakeBeach(), Jobs));
    CHECK_FALSE(cooker::ParseSeaShoreDescription(R"({"terrain": "game://models/beach.gltf", "cell_size_m": 0.5})"));
}

TEST_CASE("Waves run up a beach and back, one after the other", "[water][cooker]") {
    const asset::SeaShoreMap Map = Bake(MakeBeach());
    const water::ShoreWaveTrain Waves = water::ShoreWaveTrain::From(water::SeaComponent{});
    CHECK(Waves.HeightM > 0.3f);
    CHECK(Waves.HeightM < 0.8f);
    const auto FindAt = [&](f32 Z, f64 TimeSec) {
        const std::optional<water::ShoreWater> Water = water::FindShoreWater(Map, Waves, {30.0f, Z}, 0.0f, TimeSec);
        REQUIRE(Water);
        return *Water;
    };
    constexpr u32 Steps = 600;
    u32 RunUps = 0;
    f32 HighestM = 0.0f;
    bool WasRising = false;
    for (u32 Step = 0; Step < Steps; ++Step) {
        const f64 TimeSec = 100.0 + 0.1 * static_cast<f64>(Step);
        const bool Rising = FindAt(-1.5f, TimeSec + 0.1).RunUpM > FindAt(-1.5f, TimeSec).RunUpM;
        RunUps += Rising && !WasRising ? 1u : 0u;
        WasRising = Rising;
        CHECK_FALSE(FindAt(-18.0f, TimeSec).IsWet());
        const water::ShoreWater Shallow = FindAt(20.0f, TimeSec);
        CHECK(Shallow.HeightM <= 0.8f * Shallow.DepthM);
        HighestM = std::max(HighestM, Shallow.HeightM);
        // Without a jump from one moment to the next, also where a wave leaves the ones that are summed.
        CHECK(std::abs(FindAt(20.0f, TimeSec + 0.001).HeightM - Shallow.HeightM) < 0.05f);
        CHECK(std::abs(FindAt(-1.5f, TimeSec + 0.001).RunUpM - FindAt(-1.5f, TimeSec).RunUpM) < 0.05f);
    }
    const f32 WavesInTime = 0.1f * static_cast<f32>(Steps) / Waves.PeriodSec;
    CHECK(static_cast<f32>(RunUps) > 0.5f * WavesInTime);
    CHECK(static_cast<f32>(RunUps) < 1.5f * WavesInTime);
    CHECK(HighestM > 0.3f);
}

TEST_CASE("Spray flies up only where waves break on the beach near the camera", "[water][cooker][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Game("plana_wave_spray");
    std::vector<core::Vec3> Corners = MakeBeach();
    for (core::Vec3& Corner : Corners) {
        Corner = {-Corner.x, Corner.y, -Corner.z};  // a cooked model faces the other way than its glTF
    }
    test::WriteTerrainModel(Game.Path, "beach", Corners);
    test::WriteBytes(
        Game.Path / "beach.shore.json",
        R"({"terrain": "game://models/beach.gltf", "cell_size_m": 0.5, "wave_direction_xz": [0, -1],
            "lowest_level_m": 0.0, "highest_level_m": 0.5})"
    );
    const std::string Cooked = platform::PathToUtf8(Game.Path / "cooked");
    for (const auto& [File, Key] :
         {std::pair{"beach.gltf", "game://models/beach.gltf"},
          std::pair{"beach.shore.json", "game://water/beach.shore.json"}}) {
        const std::string Input = platform::PathToUtf8(Game.Path / File);
        REQUIRE(
            cooker::RunCookerCli(
                std::array<std::string_view, 6>{"--input", Input, "--output", Cooked, "--prefix", Key}
            ) == 0
        );
    }
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-wave-spray");
    Config.GameContentRootDirectory = platform::PathToUtf8(Game.Path);
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();

    const world::EntityId Sea = World.Spawn("Sea");
    World.AddOrReplace<world::TransformComponent>(Sea);
    World.AddOrReplace<water::SeaComponent>(Sea);
    const world::EntityId Beach = World.Spawn("Beach");
    World.AddOrReplace<world::TransformComponent>(Beach);
    World.AddOrReplace<water::SeaShoreComponent>(Beach).Shore = core::SeaShorePath("game://water/beach.shore.json");
    const world::EntityId Camera = World.Spawn("Camera");
    const core::WorldPosition64 Viewer{30.0, 2.0, 5.0};
    World.AddOrReplace<world::TransformComponent>(Camera, world::TransformComponent{.Position = Viewer});
    World.AddOrReplace<world::CameraComponent>(Camera);

    const auto CountRaised = [&] {
        u32 Raised = 0;
        std::array<core::WorldPosition64, water::WaterSpray::MaxSources> Before{};
        for (u32 Tick = 0; Tick < 600; ++Tick) {
            Engine.StepFrames(1);
            const auto* const Spray = World.TryGetResource<water::WaterSpray>();
            REQUIRE(Spray != nullptr);
            for (usize Index = 0; Index < Spray->Sources.size(); ++Index) {
                const water::WaterSpraySource& Source = Spray->Sources[Index];
                if (Source.LeftSec <= 0.0f || Source.Position == std::exchange(Before[Index], Source.Position)) {
                    continue;
                }
                ++Raised;
                const auto Water = water::FindWater(water::WaterWorld(World), Source.Position);
                REQUIRE(Water);
                CHECK(Water->Breaking > 0.0f);
                CHECK(Source.Direction.y > 0.0f);
                CHECK(std::hypot(Source.Position.X - Viewer.X, Source.Position.Z - Viewer.Z) < 46.0);
            }
        }
        return Raised;
    };
    CHECK(CountRaised() == 0u);
    World.AddOrReplace<water::WaterSprayComponent>(Sea).Effect =
        core::ParticleEffectPath("engine://particles/wave_spray.particle.json");
    CHECK(CountRaised() > 20u);
}

#endif
