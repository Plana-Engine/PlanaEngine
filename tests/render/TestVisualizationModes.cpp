#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

// Visualization modes (ARCHITECTURE 3.2 "Visualization mode"): "render" Tuning `visualization_mode` picks what the
// viewport shows; DevTools View menu and the agent `render_capture` `visualization_mode` parameter both set it.

namespace {

using namespace plana;

[[nodiscard]] const core::FieldDescriptor& VisualizationField() {
    const core::FieldDescriptor* Field =
        render_extract::RenderTuningParams::DescribeType().FindField("visualization_mode");
    REQUIRE(Field != nullptr);
    return *Field;
}

// Share of pixels whose color passes Pick(R, G, B).
template <typename PickType>
[[nodiscard]] double PixelShare(const render::ImageRgba8& Image, const PickType& Pick) {
    usize Hits = 0;
    const usize Count = usize{Image.Width} * Image.Height;
    for (usize Index = 0; Index < Count; ++Index) {
        if (Pick(
                static_cast<i32>(Image.Pixels[Index * 4u + 0u]),
                static_cast<i32>(Image.Pixels[Index * 4u + 1u]),
                static_cast<i32>(Image.Pixels[Index * 4u + 2u])
            )) {
            ++Hits;
        }
    }
    return static_cast<double>(Hits) / static_cast<double>(Count);
}

}  // namespace

TEST_CASE("Every visualization mode name maps to its own value", "[render][world][visualization]") {
    const core::FieldDescriptor& Field = VisualizationField();
    CHECK(Field.JsonKey == "visualization_mode");
    REQUIRE(Field.EnumOptions.size() == 22u);
    i64 ExpectedValue = 0;
    for (const core::EnumEntry& Option : Field.EnumOptions) {
        // Values are the GPU constants: dense, in declaration order, so a new mode is appended.
        CHECK(Option.Value == ExpectedValue);
        ++ExpectedValue;
        INFO("mode " << Option.Name);
        CHECK(Field.Description.find(Option.Name) != std::string::npos);
    }

    world::World Target;
    Target.RegisterTuning<render_extract::RenderTuningParams>();
    REQUIRE(Target.PatchTuning("render", core::Json{{"visualization_mode", "Wireframe"}}));
    CHECK(
        Target.GetTuning<render_extract::RenderTuningParams>().VisualizationMode == render::VisualizationMode::Wireframe
    );
    CHECK(Target.TuningToJson("render")["visualization_mode"] == "Wireframe");
    CHECK_FALSE(Target.PatchTuning("render", core::Json{{"visualization_mode", "ShaderComplexity"}}));
}

TEST_CASE(
    "Visualization modes render distinct images and render_capture switches one for a capture",
    "[render][visualization][agent]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path CaptureRoot = test::MakeUniqueTemporaryPath("plana_visualization_modes");
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-visualization-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.CaptureDirectory = CaptureRoot.generic_string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/local_lights.scene.json";
    Config.Window.Width = 192;
    Config.Window.Height = 128;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping visualization mode test");
    }
    // FXAA, the anti-aliasing this test was written for: TAA blends each frame with the ones before it.
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}}));
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    render::ImageRgba8 Lit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Lit, true));
    REQUIRE(Lit.IsValid());

    for (const core::EnumEntry& Option : VisualizationField().EnumOptions) {
        if (Option.Name == "Lit") {
            continue;
        }
        INFO("visualization_mode " << Option.Name);
        REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", Option.Name}}));
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Captured{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
        REQUIRE(Captured.IsValid());
        const double Difference = test::MeanAbsoluteDifference(Lit, Captured);
        INFO("mean difference from Lit " << Difference);
        // At least one 8-bit step per channel on average.
        CHECK(Difference > 1.0 / 255.0);

        if (Option.Name == "LightComplexity") {
            // The stage has overlapping point / spot lights: colored heat-map pixels, black sky.
            const double Colored = PixelShare(Captured, [](i32 R, i32 G, i32 B) {
                return std::max({R, G, B}) > 40;
            });
            INFO("light complexity colored share " << Colored);
            CHECK(Colored > 0.05);
        } else if (Option.Name == "SceneDepth") {
            // Gray levels only, near brighter than far: some light and some darker gray.
            CHECK(PixelShare(Captured, [](i32 R, i32 G, i32 B) {
                      return std::abs(R - G) > 8 || std::abs(G - B) > 8;
                  }) < 0.01);
            CHECK(PixelShare(Captured, [](i32 R, i32, i32) {
                      return R > 100;
                  }) > 0.05);
        } else if (Option.Name == "Wireframe" && TargetRenderer->GetDevice().GetProperties().SupportsWireframe) {
            // Cyan triangle edges over near-black surfaces.
            const double Edges = PixelShare(Captured, [](i32 R, i32 G, i32 B) {
                return B > 150 && G > 120 && R < 120;
            });
            INFO("wireframe edge share " << Edges);
            CHECK(Edges > 0.01);
        }
    }

    // Agent: render_capture with visualization_mode captures that mode, records it in the PNG and restores Lit.
    REQUIRE(Engine.PatchTuning("render", core::Json{{"visualization_mode", "Lit"}}));
    agent::AgentDispatcher Dispatcher(Engine);
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    REQUIRE(
        plana::test::InvokeTool(
            Dispatcher,
            "render_capture",
            {{"output_path", "captures/wireframe.png"}, {"visualization_mode", "Wireframe"}},
            Result,
            ErrorCode,
            Error
        )
    );
    CHECK(Result["visualization_mode"] == "Wireframe");
    CHECK(
        Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>().VisualizationMode ==
        render::VisualizationMode::Lit
    );
    std::string MetadataText;
    REQUIRE(render::ReadPngCaptureMetadata(*Result["output_path"].AsString(), MetadataText));
    CHECK(plana::test::ParseJsonText(MetadataText)["tuning"]["render"]["visualization_mode"] == "Wireframe");

    CHECK_FALSE(
        plana::test::InvokeTool(
            Dispatcher,
            "render_capture",
            {{"visualization_mode", "ShaderComplexity"}},
            Result,
            ErrorCode,
            Error
        )
    );
    CHECK(Error.find("LightComplexity") != std::string::npos);
    CHECK(
        Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>().VisualizationMode ==
        render::VisualizationMode::Lit
    );

    const rhi::ValidationStats Validation = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    Engine.Shutdown();
    std::error_code Ec;
    std::filesystem::remove_all(CaptureRoot, Ec);
}
