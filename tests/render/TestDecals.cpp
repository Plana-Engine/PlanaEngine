#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/DecalPlan.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/MaterialCooker.h"
#endif

namespace {

using namespace plana;

render::RenderDecal MakeDecal(f64 X, i32 SortOrder) {
    render::RenderDecal Decal{};
    Decal.WorldPosition = core::WorldPosition64{X, 0.0, 0.0};
    Decal.SortOrder = SortOrder;
    return Decal;
}

core::Vec3 MeanLitColor(const render::ImageRgba8& Image, const render::ImageRgba8& Mask) {
    core::Vec3 Sum{0.0f};
    u32 Count = 0;
    for (usize Pixel = 0; Pixel < static_cast<usize>(Mask.Width) * Mask.Height; ++Pixel) {
        const u8* Masked = &Mask.Pixels[Pixel * 4u];
        const f32 Luma = (0.2126f * static_cast<f32>(Masked[0]) + 0.7152f * static_cast<f32>(Masked[1]) +
                          0.0722f * static_cast<f32>(Masked[2])) /
            255.0f;
        if (Luma <= 0.08f) {
            continue;
        }
        const u8* Color = &Image.Pixels[Pixel * 4u];
        Sum += core::Vec3{static_cast<f32>(Color[0]), static_cast<f32>(Color[1]), static_cast<f32>(Color[2])} / 255.0f;
        ++Count;
    }
    return Count == 0 ? core::Vec3{0.0f} : Sum / static_cast<f32>(Count);
}

}  // namespace

TEST_CASE("Decals draw by sort order and keep the nearest within the budget", "[render][decals]") {
    const std::vector<render::RenderDecal> Decals{
        MakeDecal(5.0, 1),
        MakeDecal(1.0, 0),
        MakeDecal(3.0, 1),
        MakeDecal(9.0, -2)
    };
    const core::WorldPosition64 Eye{0.0, 0.0, 0.0};
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 8) == std::vector<u32>{3, 1, 0, 2});
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 4) == std::vector<u32>{3, 1, 0, 2});
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 3) == std::vector<u32>{1, 0, 2});
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 1) == std::vector<u32>{1});
    CHECK(render::PlanDecalDrawOrder(Decals, core::WorldPosition64{8.0, 0.0, 0.0}, 2) == std::vector<u32>{3, 0});
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 0).empty());
    CHECK(render::PlanDecalDrawOrder({}, Eye, 4).empty());
    const std::vector<render::RenderDecal> Ties{MakeDecal(2.0, 0), MakeDecal(-2.0, 0), MakeDecal(2.0, 0)};
    CHECK(render::PlanDecalDrawOrder(Ties, Eye, 2) == std::vector<u32>{0, 1});
}

TEST_CASE("Decal fields have snake_case keys", "[render][decals][reflection]") {
    const core::TypeDescriptor& Description = world::DecalComponent::DescribeType();
    CHECK(Description.Name == "Decal");
    const core::FieldDescriptor* Path = Description.FindField("base_color_texture_path");
    REQUIRE(Path != nullptr);
    CHECK(Path->CppName == "BaseColorTexturePath");
    CHECK(Description.FindField("opacity") != nullptr);
    CHECK(Description.FindField("roughness_blend") != nullptr);
    CHECK(Description.FindField("wetness_ratio") != nullptr);
    CHECK(Description.FindField("size_m") != nullptr);
    CHECK(Description.FindField("fade_start_angle_deg") != nullptr);
    CHECK(Description.FindField("fade_end_angle_deg") != nullptr);
    CHECK(Description.FindField("sort_order") != nullptr);
}

TEST_CASE("A decal colors the surfaces in its box that face it", "[render][decals]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(
            plana::test::InTestGame(
                plana::test::MakeGpuSceneConfig("plana-decals", "game://scenes/spot_shadow.scene.json")
            )
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping decal test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}, {"auto_exposure_enabled", false}}));
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Plain{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Plain, true));
    const core::Vec3 PlainColor = MeanLitColor(Plain, Plain);
    REQUIRE(PlainColor.r > 0.05f);

    world::World& SimWorld = Engine.GetWorld();
    const auto SpawnDecal = [&SimWorld](const core::Vec3& Color, i32 SortOrder) {
        const world::EntityId Entity = SimWorld.Spawn("TestDecal");
        world::TransformComponent Transform{};
        Transform.Position = core::WorldPosition64{-0.5, 0.0, 0.0};
        Transform.Rotation = glm::angleAxis(glm::radians(-90.0f), core::Axis::Right);
        SimWorld.AddOrReplace<world::TransformComponent>(Entity, Transform);
        auto& Decal = SimWorld.AddOrReplace<world::DecalComponent>(Entity);
        Decal.Color = Color;
        Decal.SizeM = core::Vec3{8.0f, 8.0f, 1.0f};
        Decal.SortOrder = SortOrder;
        return Entity;
    };
    const auto Capture = [&Engine]() {
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        return Image;
    };

    const world::EntityId Red = SpawnDecal(core::Vec3{1.0f, 0.05f, 0.05f}, 1);
    const render::ImageRgba8 Painted = Capture();
    test::SaveTestImage("decal_before", Plain);
    test::SaveTestImage("decal_after", Painted);
    const core::Vec3 PaintedColor = MeanLitColor(Painted, Plain);
    INFO(
        "lit floor before " << PlainColor.r << " " << PlainColor.g << ", after " << PaintedColor.r << " "
                            << PaintedColor.g
    );
    CHECK(PaintedColor.g / PaintedColor.r < 0.4f * PlainColor.g / PlainColor.r);

    const world::EntityId Green = SpawnDecal(core::Vec3{0.05f, 1.0f, 0.05f}, 0);
    const core::Vec3 RedOnTop = MeanLitColor(Capture(), Plain);
    CHECK(RedOnTop.r > RedOnTop.g);
    SimWorld.Get<world::DecalComponent>(Green).SortOrder = 2;
    const core::Vec3 GreenOnTop = MeanLitColor(Capture(), Plain);
    CHECK(GreenOnTop.g > GreenOnTop.r);

    REQUIRE(Engine.PatchTuning("render", core::Json{{"max_decals", 0}}));
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);
    REQUIRE(Engine.PatchTuning("render", core::Json{{"max_decals", 256}}));
    CHECK(MeanLitColor(Capture(), Plain).g > PlainColor.g);
    CHECK(SimWorld.IsAlive(Green));
    SimWorld.Despawn(Green);

    SimWorld.Get<world::DecalComponent>(Red).Opacity = 0.0f;
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);
    SimWorld.Get<world::DecalComponent>(Red).Opacity = 1.0f;
    {
        auto Edited = SimWorld.Get<world::TransformComponent>(Red);
        Edited.Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        SimWorld.Set(Red, Edited);
    }
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);
    CHECK(SimWorld.IsAlive(Red));
    SimWorld.Despawn(Red);
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);

    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}

#if defined(PLANA_HAS_COOKER)
TEST_CASE("Wet ground darkens before it shines, and standing water mirrors the sun", "[render][decals][cooker]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // The sun stands low in front of the camera, so the middle of the picture faces its mirror direction.
    const plana::test::ScopedTemporaryDirectory Temporary("wet_ground");
    const std::filesystem::path GameContentRoot = Temporary.Path / "content";
    const auto WriteText = [&](std::string_view RelativePath, std::string_view Text) {
        const std::filesystem::path FilePath = GameContentRoot / RelativePath;
        std::error_code Ec;
        std::filesystem::create_directories(FilePath.parent_path(), Ec);
        std::ofstream Output(FilePath, std::ios::binary | std::ios::trunc);
        REQUIRE(Output.is_open());
        Output << Text;
    };
    WriteText(
        "materials/asphalt.material.json",
        R"({"schema_version": 1, "base_color": [0.3, 0.3, 0.3, 1.0], "metallic": 0.0, "roughness": 0.8})"
    );
    WriteText("scenes/wet.scene.json", R"({
        "schema_version": 5,
        "scene_name": "wet",
        "entities": [
            {"name": "Sky", "components": {"Environment": {"sky_luminance_nits": 0.0}}},
            {"name": "Sun", "components": {
                "DirectionalLight": {"illuminance_lux": 50000.0}, "Transform": {"rotation": [-30.0, 180.0, 0.0]}
            }},
            {"name": "Camera", "components": {
                "Camera": {}, "Exposure": {"ev100": 14.0}, "Projection": {},
                "Transform": {"position": [0.0, 1.5, 0.0], "rotation": [-30.0, 0.0, 0.0]}
            }},
            {"name": "Ground", "components": {
                "Mesh": {"mesh_asset_path": "engine://primitives/box"},
                "MaterialOverride": {"material_asset_path": "game://materials/asphalt"},
                "Transform": {"position": [0.0, -0.05, 0.0], "scale": [40.0, 0.1, 40.0]}
            }},
            {"name": "Water", "components": {
                "Decal": {"opacity": 0.0, "size_m": [40.0, 40.0, 1.0]}, "Transform": {"rotation": [-90.0, 0.0, 0.0]}
            }}
        ]
    })");
    REQUIRE(
        cooker::CookMaterialFile(
            platform::PathToUtf8(GameContentRoot / "materials" / "asphalt.material.json"),
            platform::PathToUtf8(GameContentRoot / "cooked"),
            cooker::MaterialCookOptions{.LogicalKey = "game://materials/asphalt"}
        )
    );
    runtime::RuntimeConfig Config = plana::test::MakeGpuSceneConfig("plana-wet-ground", "game://scenes/wet.scene.json");
    Config.GameContentRootDirectory = platform::PathToUtf8(GameContentRoot);
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping wet ground test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}, {"auto_exposure_enabled", false}}));

    struct GroundLight {
        i32 Glare = 0;
        i32 Side = 0;
    };
    const auto LightAt = [&Engine](f32 WetnessRatio) {
        Engine.GetWorld().Each<world::DecalComponent>([&](world::EntityId, world::DecalComponent& Decal) {
            Decal.WetnessRatio = WetnessRatio;
        });
        REQUIRE(Engine.StepFrames(4) == 4ULL);
        render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        test::SaveTestImage(std::format("wet_ground_{:.2f}", WetnessRatio), Image);
        const auto Green = [&Image](u32 X, u32 Y) {
            return static_cast<i32>(Image.Pixels[(static_cast<usize>(Y) * Image.Width + X) * 4u + 1u]);
        };
        return GroundLight{
            .Glare = Green(Image.Width / 2u, Image.Height / 2u),
            .Side = Green(Image.Width / 16u, Image.Height * 7u / 8u),
        };
    };

    const GroundLight Dry = LightAt(0.0f);
    REQUIRE(Dry.Side > 30);
    REQUIRE(Dry.Glare < 250);
    GroundLight Drier = Dry;
    for (const f32 WetnessRatio : {0.2f, 0.4f, 0.7f}) {
        const GroundLight Damp = LightAt(WetnessRatio);
        INFO("wetness " << WetnessRatio << ": glare " << Drier.Glare << " -> " << Damp.Glare);
        CHECK(Damp.Glare < Drier.Glare);
        CHECK(Damp.Side < Drier.Side);
        Drier = Damp;
    }
    const GroundLight Puddle = LightAt(1.0f);
    INFO("puddle glare " << Puddle.Glare << ", side " << Puddle.Side << ", dry side " << Dry.Side);
    CHECK(Puddle.Glare > Dry.Glare);
    CHECK(Puddle.Side < Dry.Side);

    CHECK(Engine.TryGetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}
#endif
