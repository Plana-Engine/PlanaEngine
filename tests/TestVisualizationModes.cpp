#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <system_error>

#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/core/Reflection.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningStore.h"

// Visualization modes (ARCHITECTURE 3.2 "Visualization mode"): engine Tuning `visualization_mode` picks what the
// viewport shows; DevTools View menu and the agent `render_capture` `visualization_mode` parameter both set it.

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] const core::FieldDescriptor& VisualizationField() {
    const core::FieldDescriptor* Field = world::EngineTuningParams::DescribeType().FindField("visualization_mode");
    REQUIRE(Field != nullptr);
    return *Field;
}

// Mean absolute difference per channel (0..255) between two same-sized captures.
[[nodiscard]] double MeanAbsoluteDifference(const render::ImageRgba8& Lhs, const render::ImageRgba8& Rhs) {
    REQUIRE(Lhs.Pixels.size() == Rhs.Pixels.size());
    double Sum = 0.0;
    for (usize Index = 0; Index < Lhs.Pixels.size(); Index += 4u) {
        for (usize Channel = 0; Channel < 3u; ++Channel) {
            Sum +=
                std::abs(static_cast<int>(Lhs.Pixels[Index + Channel]) - static_cast<int>(Rhs.Pixels[Index + Channel]));
        }
    }
    const usize ChannelCount = (Lhs.Pixels.size() / 4u) * 3u;
    return Sum / static_cast<double>(ChannelCount);
}

// Share of pixels whose color passes Pick(R, G, B).
template <typename PickType>
[[nodiscard]] double PixelShare(const render::ImageRgba8& Image, const PickType& Pick) {
    usize Hits = 0;
    const usize Count = usize{Image.Width} * Image.Height;
    for (usize Index = 0; Index < Count; ++Index) {
        if (Pick(
                static_cast<int>(Image.Pixels[Index * 4u + 0u]),
                static_cast<int>(Image.Pixels[Index * 4u + 1u]),
                static_cast<int>(Image.Pixels[Index * 4u + 2u])
            )) {
            ++Hits;
        }
    }
    return static_cast<double>(Hits) / static_cast<double>(Count);
}

}  // namespace

TEST_CASE("Every visualization mode name maps to its own value", "[world][visualization]") {
    const core::FieldDescriptor& Field = VisualizationField();
    CHECK(Field.JsonKey == "visualization_mode");
    REQUIRE(Field.EnumOptions.size() == 21u);
    i64 ExpectedValue = 0;
    for (const core::EnumEntry& Option : Field.EnumOptions) {
        // Values are the GPU constants: dense, in declaration order, so a new mode is appended.
        CHECK(Option.Value == ExpectedValue);
        ++ExpectedValue;
        INFO("mode " << Option.Name);
        CHECK(Field.Description.find(Option.Name) != std::string::npos);
    }

    world::TuningStore Tuning;
    std::string Error;
    REQUIRE(Tuning.PatchFromJson(nlohmann::json{{"visualization_mode", "Wireframe"}}, Error));
    CHECK(Tuning.GetEngineParams().VisualizationMode == world::TuningVisualizationMode::Wireframe);
    CHECK(Tuning.ToJson()["engine"]["visualization_mode"] == "Wireframe");
    CHECK_FALSE(Tuning.PatchFromJson(nlohmann::json{{"visualization_mode", "ShaderComplexity"}}, Error));
}

TEST_CASE(
    "Visualization modes render distinct images and render_capture switches one for a capture",
    "[render][visualization][agent]"
) {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const std::filesystem::path CaptureRoot = test::MakeUniqueTemporaryPath("plana_visualization_modes");
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-visualization-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.CaptureDirectory = CaptureRoot.generic_string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/m7_local_lights.scene.json";
    Config.Window.Width = 192;
    Config.Window.Height = 128;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping visualization mode test");
    }
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    render::ImageRgba8 Lit{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Lit, true));
    REQUIRE(Lit.IsValid());

    std::string PatchError;
    for (const core::EnumEntry& Option : VisualizationField().EnumOptions) {
        if (Option.Name == "Lit") {
            continue;
        }
        INFO("visualization_mode " << Option.Name);
        REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"visualization_mode", Option.Name}}, PatchError));
        REQUIRE(Engine.StepFrames(2) == 2ULL);
        render::ImageRgba8 Captured{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
        REQUIRE(Captured.IsValid());
        const double Difference = MeanAbsoluteDifference(Lit, Captured);
        INFO("mean difference from Lit " << Difference);
        CHECK(Difference > 1.0);

        if (Option.Name == "LightComplexity") {
            // The stage has overlapping point / spot lights: colored heat-map pixels, black sky.
            const double Colored = PixelShare(Captured, [](int R, int G, int B) {
                return std::max({R, G, B}) > 40;
            });
            INFO("light complexity colored share " << Colored);
            CHECK(Colored > 0.05);
        } else if (Option.Name == "SceneDepth") {
            // Gray levels only, near brighter than far: some light and some darker gray.
            CHECK(PixelShare(Captured, [](int R, int G, int B) {
                      return std::abs(R - G) > 8 || std::abs(G - B) > 8;
                  }) < 0.01);
            CHECK(PixelShare(Captured, [](int R, int, int) {
                      return R > 100;
                  }) > 0.05);
        } else if (Option.Name == "Wireframe" && TargetRenderer->GetDevice().GetProperties().SupportsWireframe) {
            // Cyan triangle edges over near-black surfaces.
            const double Edges = PixelShare(Captured, [](int R, int G, int B) {
                return B > 150 && G > 120 && R < 120;
            });
            INFO("wireframe edge share " << Edges);
            CHECK(Edges > 0.01);
        }
    }

    // Agent: render_capture with visualization_mode captures that mode, records it in the PNG and restores Lit.
    REQUIRE(Engine.GetTuning().PatchFromJson(nlohmann::json{{"visualization_mode", "Lit"}}, PatchError));
    agent::AgentDispatcher Dispatcher(Engine);
    nlohmann::json Result;
    int ErrorCode = 0;
    std::string Error;
    REQUIRE(Dispatcher.InvokeMethod(
        "render_capture",
        {{"output_path", "captures/wireframe.png"}, {"visualization_mode", "Wireframe"}},
        Result,
        ErrorCode,
        Error
    ));
    CHECK(Result["visualization_mode"] == "Wireframe");
    CHECK(Engine.GetTuning().GetEngineParams().VisualizationMode == world::TuningVisualizationMode::Lit);
    std::string MetadataText;
    REQUIRE(render::ReadPngCaptureMetadata(Result["output_path"].get<std::string>(), MetadataText));
    CHECK(nlohmann::json::parse(MetadataText)["tuning"]["engine"]["visualization_mode"] == "Wireframe");

    CHECK_FALSE(
        Dispatcher
            .InvokeMethod("render.capture", {{"visualization_mode", "ShaderComplexity"}}, Result, ErrorCode, Error)
    );
    CHECK(Error.find("LightComplexity") != std::string::npos);
    CHECK(Engine.GetTuning().GetEngineParams().VisualizationMode == world::TuningVisualizationMode::Lit);

    const rhi::ValidationStats Validation = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    Engine.Shutdown();
    std::error_code Ec;
    std::filesystem::remove_all(CaptureRoot, Ec);
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
