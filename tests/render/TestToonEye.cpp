#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

constexpr u32 ViewSize = 240u;

// A box whose front is DistanceM before the camera, on a face that looks at the camera.
[[nodiscard]] render::RenderObject MakeFacePart(const char* Material, f32 Bottom, f32 Size, f32 DistanceM) {
    render::RenderObject Part{};
    Part.MeshKind = render::RenderMeshKind::Box;
    Part.MaterialOverridePath = core::StringId::FromText(Material);
    Part.UseBindlessChecker = false;
    Part.WaitForAssetLoad = true;
    Part.WorldPosition = core::WorldPosition64{0.0, Bottom + Size * 0.5f, -DistanceM - 0.001f};
    Part.Scale = core::Vec3{Size, Size, 0.002f};
    Part.HasFaceFrame = true;
    Part.FaceCenterWorld = core::WorldPosition64{0.0, 0.0, -0.4};
    Part.FaceForward = core::Vec3{0.0f, 0.0f, 1.0f};
    Part.FaceRight = core::Vec3{-1.0f, 0.0f, 0.0f};
    return Part;
}

}  // namespace

TEST_CASE("Toon eye layers shade under a lid only and keep painted black and highlights", "[render][toon]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Temporary("plana_toon_eye_test");
    platform::VirtualFileSystem Files;
    Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Files, Jobs));
    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = ViewSize;
    Config.Height = ViewSize;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    Config.Files = &Files;
    Config.Assets = &Assets;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping toon eye test");
    }

    const auto Register = [&](const char* Key, asset::MaterialPartRole Role, u32 ToonFlags) {
        asset::MaterialAssetData Material{};
        Material.Description.ShadingModel = asset::ShadingModelId::Toon;
        Material.Description.PartRole = Role;
        Material.Description.ToonFlags = ToonFlags;
        return Assets.RegisterMemoryMaterial(Key, std::move(Material));
    };
    using asset::MaterialPartRole;
    using asset::MaterialToonFlags;
    const asset::MaterialLease White = Register("engine://test/white", MaterialPartRole::Eye, MaterialToonFlags::None);
    const asset::MaterialLease Highlight =
        Register("engine://test/highlight", MaterialPartRole::Eye, MaterialToonFlags::PaintedEyeHighlights);
    const asset::MaterialLease Iris = Register(
        "engine://test/iris",
        MaterialPartRole::Eye,
        MaterialToonFlags::EyeParallax | MaterialToonFlags::PaintedEyeHighlights
    );
    const asset::MaterialLease Lid = Register("engine://test/lid", MaterialPartRole::Face, MaterialToonFlags::None);

    // Luma of a square whose middle lies HeightM above the middle of the view.
    const auto Measure = [&](std::vector<render::RenderObject> Parts, f32 HeightM, f32 HalfSizeM) {
        render::RenderScene Scene{};
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 0.0, 0.0};
        Scene.Camera.Forward = core::Axis::Forward;
        Scene.Camera.AspectRatio = 1.0f;
        Scene.Camera.FovYRadians = 0.16f;
        Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
        Scene.PostProcess.AutoExposureEnabled = false;
        Scene.SunDirection = core::Vec3{0.0f, 0.0f, 1.0f};
        Scene.Toon.Shading.Eyes.LayersBlend = 1.0f;
        Scene.Objects = std::move(Parts);
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < 3u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        constexpr f32 PixelsPerMeter = 5000.0f;
        const auto Row = static_cast<u32>(120.0f - HeightM * PixelsPerMeter);
        const auto Half = static_cast<u32>(HalfSizeM * PixelsPerMeter);
        return test::MeanLuma(Image, 120u - Half, Row - Half, 120u + Half, Row + Half);
    };
    const auto MeasureUnder = [&](const char* Below, const char* Above) {
        return Measure(
            {MakeFacePart(Below, -0.02f, 0.04f, 0.300f), MakeFacePart(Above, 0.0f, 0.02f, 0.296f)},
            -0.003f,
            0.001f
        );
    };

    const double Open = Measure({MakeFacePart("engine://test/white", -0.02f, 0.04f, 0.300f)}, -0.003f, 0.001f);
    CHECK(MeasureUnder("engine://test/white", "engine://test/lid") < Open * 0.9);
    CHECK(MeasureUnder("engine://test/white", "engine://test/iris") == Catch::Approx(Open).epsilon(0.02));
    CHECK(MeasureUnder("engine://test/highlight", "engine://test/lid") == Catch::Approx(Open).epsilon(0.02));

    render::RenderObject BlackIris = MakeFacePart("engine://test/iris", -0.01f, 0.02f, 0.300f);
    BlackIris.TintColor = core::Vec4{0.001f, 0.001f, 0.001f, 1.0f};
    for (const f32 HeightM : {-0.008f, 0.0f, 0.008f}) {
        CHECK(Measure({BlackIris}, HeightM, 0.001f) < 0.03);
    }

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CAPTURE(Validation.Messages);
    CHECK(Validation.ErrorCount == 0u);
    TargetRenderer.Shutdown();
}
