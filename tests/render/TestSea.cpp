#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestTerrainModel.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/water/Water.h"
#include "plana/world/Components.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/MaterialCooker.h"

namespace {

using namespace plana;

void WriteTextFile(const std::filesystem::path& FilePath, std::string_view Text) {
    std::filesystem::create_directories(FilePath.parent_path());
    std::ofstream Output(FilePath, std::ios::binary | std::ios::trunc);
    REQUIRE(Output.is_open());
    Output << Text;
}

// Falls toward +z and is 1.6 m under a sea 0.4 m below its origin where it is measured.
void CookBeach(const std::filesystem::path& GameContentRoot) {
    const auto CornerAt = [](f32 X, f32 Z) {
        return core::Vec3{-X, -2.0f - 0.05f * Z, -Z};  // a cooked model faces the other way than its glTF
    };
    const std::vector<core::Vec3> Corners = {
        CornerAt(-40.0f, -80.0f),
        CornerAt(-40.0f, 120.0f),
        CornerAt(40.0f, 120.0f),
        CornerAt(-40.0f, -80.0f),
        CornerAt(40.0f, 120.0f),
        CornerAt(40.0f, -80.0f),
    };
    plana::test::WriteTerrainModel(GameContentRoot, "beach", Corners);
    WriteTextFile(
        GameContentRoot / "beach.shore.json",
        R"({"terrain": "game://models/beach.gltf", "cell_size_m": 0.5, "wave_direction_xz": [0.2, -1.0],
            "lowest_level_m": -1.0, "highest_level_m": 1.0})"
    );
    const std::string Cooked = platform::PathToUtf8(GameContentRoot / "cooked");
    for (const auto& [File, Key] :
         {std::pair{"beach.gltf", "game://models/beach.gltf"},
          std::pair{"beach.shore.json", "game://water/beach.shore.json"}}) {
        const std::string Input = platform::PathToUtf8(GameContentRoot / File);
        const std::array<std::string_view, 6> Arguments{"--input", Input, "--output", Cooked, "--prefix", Key};
        REQUIRE(cooker::RunCookerCli(Arguments) == 0);
    }
}

[[nodiscard]] u32 CenterBrightness(const render::ImageRgba8& Image) {
    const usize Center = (static_cast<usize>(Image.Height / 2u) * Image.Width + Image.Width / 2u) * 4u;
    return u32{Image.Pixels[Center]} + Image.Pixels[Center + 1u] + Image.Pixels[Center + 2u];
}

}  // namespace

TEST_CASE("The sea is drawn where it carries things", "[render][shader][water]") {
    const bool OnBeach = GENERATE(false, true);
    CAPTURE(OnBeach);
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::test::ScopedTemporaryDirectory Temporary("sea_drawn");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const std::filesystem::path MaterialFile = GameContentRoot / "materials" / "height.material.json";
    // The higher the water, the brighter it is.
    WriteTextFile(
        GameContentRoot / "shaders" / "Height.slang",
        R"(import SurfaceMaterial;

public struct CustomSurface : ISurfaceMaterial {
    public __init() {}

    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.BaseColor = float4(0.0, 0.0, 0.0, 1.0);
        Out.DielectricF0 = float3(0.0, 0.0, 0.0);
        Out.Ao = 0.0;
        Out.EmissiveNits = (Input.CameraRelativePosition.y - Input.Sea.LevelY + 1.5) * 3000.0;
        return Out;
    }
};
)"
    );
    WriteTextFile(
        MaterialFile,
        R"({"schema_version": 1, "alpha_mode": "Blend", "custom_shader": "game://shaders/Height.slang"})"
    );
    REQUIRE(
        cooker::CookMaterialFile(
            platform::PathToUtf8(MaterialFile),
            platform::PathToUtf8(GameContentRoot / "cooked"),
            cooker::MaterialCookOptions{.LogicalKey = "game://materials/height.material.json"}
        )
    );
    if (OnBeach) {
        CookBeach(GameContentRoot);
    }
    runtime::RuntimeConfig Config =
        plana::test::MakeGpuSceneConfig("plana-sea", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping the sea test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"auto_exposure_enabled", false}}));
    plana::test::TurnOffAntiAliasingForGolden(Engine);

    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.FindEntityByName("MainCamera");
    REQUIRE(Camera.IsValid());
    auto CameraTransform = World.Get<world::TransformComponent>(Camera);
    CameraTransform.Position = core::WorldPosition64{40.0, 55.0, -30.0};
    CameraTransform.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{-90.0f, 0.0f, 0.0f});
    World.Set(Camera, CameraTransform);
    const world::EntityId Sea = World.Spawn("Sea");
    World.AddOrReplace<world::TransformComponent>(
        Sea,
        world::TransformComponent{
            .Position = core::WorldPosition64{0.0, 50.0, 0.0},
            .Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 35.0f, 0.0f}),
        }
    );
    if (OnBeach) {
        const world::EntityId Beach = World.Spawn("Beach");
        World.AddOrReplace<world::TransformComponent>(
            Beach,
            world::TransformComponent{
                .Position = CameraTransform.Position.Translated(core::Vec3{0.0f, -4.6f, 0.0f}),
                .Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, -20.0f, 0.0f}),
            }
        );
        World.AddOrReplace<water::SeaShoreComponent>(
            Beach,
            water::SeaShoreComponent{.Shore = core::SeaShorePath("game://water/beach.shore.json")}
        );
    }
    World.AddOrReplace<water::SeaComponent>(
        Sea,
        water::SeaComponent{
            .WindSpeedMps = 12.0f,
            .Material = core::MaterialPath("game://materials/height.material.json")
        }
    );

    std::vector<std::pair<f64, u32>> HeightAndBrightness;
    constexpr u32 LooksInOneWave = 11;  // of the beach, which come every 7 s
    for (u32 Look = 0; Look < LooksInOneWave; ++Look) {
        REQUIRE(Engine.StepFrames(41) == 41);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        const auto Water = water::FindWater(water::WaterWorld(World), CameraTransform.Position);
        if (!Water) {
            FAIL("no water under the camera");
            return;
        }
        HeightAndBrightness.emplace_back(Water->Surface.Y, CenterBrightness(Image));
    }
    std::ranges::sort(HeightAndBrightness);
    for (const auto& [Height, Brightness] : HeightAndBrightness) {
        UNSCOPED_INFO("height " << Height << " brightness " << Brightness);
    }
    CHECK(HeightAndBrightness.back().first > HeightAndBrightness.front().first + 0.2);
    CHECK(HeightAndBrightness.back().second > HeightAndBrightness.front().second + 15u);
    CHECK(std::ranges::is_sorted(HeightAndBrightness, [](const auto& Lower, const auto& Higher) {
        return Lower.second + 2u < Higher.second;
    }));
    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}
#endif
