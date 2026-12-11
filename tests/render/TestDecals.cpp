#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/render/DecalPlan.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// Projected decals: draw order and budget (DecalPlan.h), and what they do to the lit floor of spot_shadow.

namespace {

using namespace plana;

render::RenderDecal MakeDecal(f64 X, i32 SortOrder) {
    render::RenderDecal Decal{};
    Decal.WorldPosition = core::WorldPosition64{X, 0.0, 0.0};
    Decal.SortOrder = SortOrder;
    return Decal;
}

// Mean of each color channel (0..1) over the pixels whose luma in Mask is above 0.08: the floor the spot light
// reaches.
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
    // Within the budget every decal is kept: lower orders first, scene order among equal ones.
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 8) == std::vector<u32>{3, 1, 0, 2});
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 4) == std::vector<u32>{3, 1, 0, 2});
    // Over the budget the farthest go first.
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 3) == std::vector<u32>{1, 0, 2});
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 1) == std::vector<u32>{1});
    CHECK(render::PlanDecalDrawOrder(Decals, core::WorldPosition64{8.0, 0.0, 0.0}, 2) == std::vector<u32>{3, 0});
    CHECK(render::PlanDecalDrawOrder(Decals, Eye, 0).empty());
    CHECK(render::PlanDecalDrawOrder({}, Eye, 4).empty());
    // Equally far decals keep scene order for the budget too.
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
    CHECK(Description.FindField("size_m") != nullptr);
    CHECK(Description.FindField("fade_start_angle_deg") != nullptr);
    CHECK(Description.FindField("fade_end_angle_deg") != nullptr);
    CHECK(Description.FindField("sort_order") != nullptr);
}

TEST_CASE("A decal colors the surfaces in its box that face it", "[render][decals]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    if (!Engine.Initialize(
            plana::test::MakeGpuSceneConfig("plana-decals", PLANA_TEST_SCENE_DIR "/spot_shadow.scene.json")
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping decal test");
    }
    Engine.GetRenderTuning().EditParams([](runtime::RenderTuningParams& Params) {
        Params.AutoExposureEnabled = false;
    });
    REQUIRE(Engine.StepFrames(4) == 4ULL);
    render::ImageRgba8 Plain{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Plain, true));
    const core::Vec3 PlainColor = MeanLitColor(Plain, Plain);
    REQUIRE(PlainColor.r > 0.05f);

    // An 8 m square projected straight down onto the floor around the lit area, no texture: solid Color.
    world::World& SimWorld = Engine.GetWorld();
    const auto SpawnDecal = [&SimWorld](const core::Vec3& Color, i32 SortOrder) {
        const world::EntityId Entity = SimWorld.Spawn("TestDecal");
        auto& Transform = SimWorld.AddOrReplace<world::TransformComponent>(Entity);
        Transform.Position = core::WorldPosition64{-0.5, 0.0, 0.0};
        Transform.Rotation = glm::angleAxis(glm::radians(-90.0f), core::Axis::Right);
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
    (void)test::SaveTestImage("decal_before", Plain);
    (void)test::SaveTestImage("decal_after", Painted);
    const core::Vec3 PaintedColor = MeanLitColor(Painted, Plain);
    INFO(
        "lit floor before " << PlainColor.r << " " << PlainColor.g << ", after " << PaintedColor.r << " "
                            << PaintedColor.g
    );
    CHECK(PaintedColor.g / PaintedColor.r < 0.4f * PlainColor.g / PlainColor.r);

    // A green decal of lower order lies under the red one; raising it above puts green on top.
    const world::EntityId Green = SpawnDecal(core::Vec3{0.05f, 1.0f, 0.05f}, 0);
    const core::Vec3 RedOnTop = MeanLitColor(Capture(), Plain);
    CHECK(RedOnTop.r > RedOnTop.g);
    SimWorld.TryGet<world::DecalComponent>(Green)->SortOrder = 2;
    const core::Vec3 GreenOnTop = MeanLitColor(Capture(), Plain);
    CHECK(GreenOnTop.g > GreenOnTop.r);

    // The render quality tier's decal budget: none drawn at 0, both again at the default.
    REQUIRE(Engine.GetRenderQualityTuning().PatchFromJson(
        core::Json{{"max_decals", 0}},
        runtime::RenderQualityProfileName(runtime::RenderQuality::High)
    ));
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);
    REQUIRE(Engine.GetRenderQualityTuning().PatchFromJson(
        core::Json{{"max_decals", 256}},
        runtime::RenderQualityProfileName(runtime::RenderQuality::High)
    ));
    CHECK(MeanLitColor(Capture(), Plain).g > PlainColor.g);
    CHECK(SimWorld.Despawn(Green));

    // Opacity 0, a projection along the floor (the floor faces away from it) or no decal leave the floor as it was.
    SimWorld.TryGet<world::DecalComponent>(Red)->Opacity = 0.0f;
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);
    SimWorld.TryGet<world::DecalComponent>(Red)->Opacity = 1.0f;
    SimWorld.TryGet<world::TransformComponent>(Red)->Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);
    CHECK(SimWorld.Despawn(Red));
    CHECK(test::MeanAbsoluteDifference(Capture(), Plain) < 0.002);

    CHECK(Engine.GetRenderer()->GetDevice().GetValidationStats().ErrorCount == 0u);
    Engine.Shutdown();
}
