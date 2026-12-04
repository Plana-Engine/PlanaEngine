#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstring>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestGpu.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render/ToneMapLut.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"

namespace {

std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

}  // namespace

TEST_CASE("M3 glTF 2.0 Bindless PBR, Split-Sum IBL, 4-Cascade CSM, and PostFX", "[render][pbr][m3]") {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m3-pbr-test";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "engine://scenes/m3_pbr_showcase.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    plana::runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless PBR test");
    }

    // 1. Step frames and verify async streaming / RenderGraph v2 passes execute without stalls
    REQUIRE(Engine.StepFrames(4) == 4);

    plana::render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const nlohmann::json GraphJson = TargetRenderer->GetLastRenderGraph().Inspect();
    REQUIRE(GraphJson.contains("scheduled_passes"));
    REQUIRE(GraphJson["scheduled_passes"].size() >= 9u);

    const auto& LastStats = TargetRenderer->GetLastFrameStats();
    REQUIRE(LastStats.ShadowCascadesRendered == 4u);
    REQUIRE(LastStats.InstancesSubmitted >= 5u);

    // 2. Exercise interchangeable Tone Mappers, VisualizationMode enum, and AA color consistency
    const auto ComputeMeanRgb = [](const plana::render::ImageRgba8& Image, bool& OutAllOpaque) {
        OutAllOpaque = true;
        double Sum = 0.0;
        const std::size_t PixelCount = static_cast<std::size_t>(Image.Width) * Image.Height;
        for (std::size_t Index = 0; Index < PixelCount; ++Index) {
            Sum += static_cast<double>(Image.Pixels[Index * 4u + 0u]) +
                static_cast<double>(Image.Pixels[Index * 4u + 1u]) + static_cast<double>(Image.Pixels[Index * 4u + 2u]);
            if (Image.Pixels[Index * 4u + 3u] != 255u) {
                OutAllOpaque = false;
            }
        }
        return Sum / static_cast<double>(PixelCount * 3u);
    };

    std::string PatchError;
    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"tone_mapper", "Aces"},
            {"anti_aliasing", "None"},
            {"auto_exposure_enabled", false},
            {"exposure_compensation_ev", 0.0f},
            {"visualization_mode", "Lit"},
        },
        PatchError
    ));
    plana::render::ImageRgba8 ImageNone{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ImageNone, true));
    bool OpaqueNone = false;
    const double MeanNone = ComputeMeanRgb(ImageNone, OpaqueNone);
    REQUIRE(OpaqueNone);

    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"anti_aliasing", "Fxaa"}}, PatchError));
    plana::render::ImageRgba8 ImageFxaa{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ImageFxaa, true));
    bool OpaqueFxaa = false;
    const double MeanFxaa = ComputeMeanRgb(ImageFxaa, OpaqueFxaa);
    REQUIRE(OpaqueFxaa);

    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"anti_aliasing", "Taa"}}, PatchError));
    REQUIRE(Engine.StepFrames(3) == 3);
    plana::render::ImageRgba8 ImageTaa{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ImageTaa, true));
    bool OpaqueTaa = false;
    const double MeanTaa = ComputeMeanRgb(ImageTaa, OpaqueTaa);
    REQUIRE(OpaqueTaa);

    // None, FXAA, and TAA must preserve identical overall scene brightness/tint (within 2/255)
    REQUIRE(std::abs(MeanNone - MeanFxaa) < 2.0);
    REQUIRE(std::abs(MeanNone - MeanTaa) < 2.0);

    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"tone_mapper", "Agx"},
            {"visualization_mode", "WorldNormal"},
        },
        PatchError
    ));
    REQUIRE(Engine.StepFrames(2) == 2);

    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"tone_mapper", "Neutral"},
            {"anti_aliasing", "None"},
            {"auto_exposure_enabled", true},
            {"visualization_mode", "Lit"},
        },
        PatchError
    ));
    REQUIRE(Engine.StepFrames(2) == 2);

    // Every tone mapper renders an opaque frame whose mid-tones stay near Neutral's; Tony McMapface loads its
    // LUT next to the shaders (it would otherwise fall back to Neutral and match it exactly).
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"auto_exposure_enabled", false}}, PatchError));
    plana::render::ImageRgba8 ImageNeutral{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(ImageNeutral, true));
    bool OpaqueNeutral = false;
    const double MeanNeutral = ComputeMeanRgb(ImageNeutral, OpaqueNeutral);
    REQUIRE(OpaqueNeutral);
    for (const char* Mapper : {"Aces", "Agx", "AgxPunchy", "Gt", "Gt7", "TonyMcMapface"}) {
        REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"tone_mapper", Mapper}}, PatchError));
        plana::render::ImageRgba8 Image{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Image, true));
        bool Opaque = false;
        const double Mean = ComputeMeanRgb(Image, Opaque);
        INFO("Tone mapper " << Mapper << " mean=" << Mean << " neutral mean=" << MeanNeutral);
        REQUIRE(Opaque);
        REQUIRE(std::abs(Mean - MeanNeutral) < 40.0);
        if (std::string_view{Mapper} == "TonyMcMapface") {
            REQUIRE(TargetRenderer->Inspect()["exposure"]["tony_lut_loaded"].get<bool>());
            REQUIRE(Image.Pixels != ImageNeutral.Pixels);
        }
    }

    const plana::rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    INFO("Validation Errors=" << Value.ErrorCount << " Warnings=" << Value.WarningCount);
    REQUIRE(Value.ErrorCount == 0);
    REQUIRE(Value.WarningCount == 0);

    Engine.Shutdown();
}

TEST_CASE("Tone map LUT: R9G9B9E5 DDS volume decodes to the strip ToneMap.slang samples", "[render][tonemap]") {
    constexpr plana::u32 Size = 2;
    constexpr std::size_t SizeZ = Size;
    constexpr std::size_t TexelRgb9e5 = (1 * SizeZ + 0) * SizeZ + 1;  // R=1, G=0, B=1
    std::vector<plana::u8> Dds(148 + SizeZ * SizeZ * SizeZ * 4, 0);
    const auto Put = [&Dds](std::size_t Offset, plana::u32 Value) {
        std::memcpy(Dds.data() + Offset, &Value, 4);
    };
    Put(0, 0x20534444u);  // "DDS "
    Put(4, 124);
    Put(12, Size);
    Put(16, Size);
    Put(24, Size);
    Put(76, 32);
    Put(84, 0x30315844u);  // "DX10"
    Put(128, 67);  // DXGI_FORMAT_R9G9B9E5_SHAREDEXP
    Put(132, 4);  // TEXTURE3D
    // Texel (R=1, G=0, B=1): exponent 15 + 9 - 8 = 16 makes mantissa 256 -> 1.0, 128 -> 0.5, 64 -> 0.25.
    const plana::u32 Packed = 256u | (128u << 9u) | (64u << 18u) | (16u << 27u);
    Put(148 + TexelRgb9e5 * 4, Packed);

    plana::render::DecodedLut3D Lut;
    std::string Error;
    REQUIRE(plana::render::DecodeRgb9e5DdsLut(Dds, Lut, Error));
    REQUIRE(Lut.Size == Size);
    const std::size_t Source = TexelRgb9e5 * 3;
    REQUIRE(Lut.Rgb[Source + 0] == Catch::Approx(1.0f));
    REQUIRE(Lut.Rgb[Source + 1] == Catch::Approx(0.5f));
    REQUIRE(Lut.Rgb[Source + 2] == Catch::Approx(0.25f));

    // Strip: X = B * Size + R, Y = G -> texel (3, 0) of a 4x2 RGBA16F image; half 1.0 = 0x3C00, 0.5 = 0x3800.
    const std::vector<plana::u16> Strip = plana::render::BuildLutStripRgba16F(Lut);
    REQUIRE(Strip.size() == SizeZ * SizeZ * SizeZ * 4);
    REQUIRE(Strip[3 * 4 + 0] == 0x3C00u);
    REQUIRE(Strip[3 * 4 + 1] == 0x3800u);
    REQUIRE(Strip[3 * 4 + 2] == 0x3400u);
    REQUIRE(Strip[3 * 4 + 3] == 0x3C00u);

    Dds[84] = 0;  // no DX10 header
    REQUIRE_FALSE(plana::render::DecodeRgb9e5DdsLut(Dds, Lut, Error));
}
