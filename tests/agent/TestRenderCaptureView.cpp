#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

struct ViewCaptureFixture {
    std::filesystem::path CaptureRoot = test::MakeUniqueTemporaryPath("plana_capture_view");
    runtime::Runtime Engine;

    ViewCaptureFixture() = default;
    ViewCaptureFixture(const ViewCaptureFixture&) = delete;
    ViewCaptureFixture& operator=(const ViewCaptureFixture&) = delete;
    ViewCaptureFixture(ViewCaptureFixture&&) = delete;
    ViewCaptureFixture& operator=(ViewCaptureFixture&&) = delete;
    ~ViewCaptureFixture() {
        Engine.Shutdown();
        std::error_code Ec;
        std::filesystem::remove_all(CaptureRoot, Ec);
    }

    [[nodiscard]] bool Start(runtime::GraphicsMode Graphics) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-capture-view-test";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = Graphics;
        Config.EnableGpuValidation = true;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        std::filesystem::copy(
            test::GetTestGameContentDirectory(),
            CaptureRoot,
            std::filesystem::copy_options::recursive
        );
        Config.CaptureDirectory = CaptureRoot.generic_string();
        Config.GameContentRootDirectory = CaptureRoot.generic_string();
        Config.InitialScenePath = "game://scenes/local_lights.scene.json";
        Config.Window.Width = 192;
        Config.Window.Height = 128;
        return Engine.Initialize(Config).has_value();
    }

    [[nodiscard]] world::TransformComponent GetCameraPose() {
        const world::World& World = Engine.GetWorld();
        const auto* const Pose = World.TryGet<world::TransformComponent>(world::ActiveCameraOf(World));
        REQUIRE(Pose != nullptr);
        return *Pose;
    }
};

[[nodiscard]] core::Json ToJson(const core::WorldPosition64& Position) {
    return core::FieldCodec<core::WorldPosition64>::ToJson(Position);
}

[[nodiscard]] render::ImageRgba8 LoadCapture(const core::Json& Result) {
    core::Result<render::ImageRgba8> Image = render::LoadPng(Result.StringOr("path"));
    REQUIRE(Image);
    return *std::move(Image);
}

}  // namespace

TEST_CASE("render_capture looks from a chosen view and leaves the camera alone", "[agent][render][capture]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ViewCaptureFixture Fixture;
    if (!Fixture.Start(runtime::GraphicsMode::Required)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping capture view test");
    }
    runtime::Runtime& Engine = Fixture.Engine;
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}}));
    REQUIRE(Engine.StepFrames(3) == 3ULL);

    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Capture = [&](const std::string& Name, const core::Json& View) {
        core::Json Params{{"path", "capture/" + Name + ".png"}};
        if (!View.IsNull()) {
            Params["view"] = View;
        }
        core::Json Result;
        i32 ErrorCode = 0;
        std::string Error;
        const bool Ok = test::InvokeTool(Dispatcher, "render_capture", Params, Result, ErrorCode, Error);
        INFO(Error);
        REQUIRE(Ok);
        return Result;
    };

    const world::TransformComponent CameraBefore = Fixture.GetCameraPose();
    const core::Json CameraView{
        {"position", ToJson(CameraBefore.Position)},
        {"look_at", ToJson(CameraBefore.Position.Translated(CameraBefore.GetForward() * 5.0f))},
    };
    const core::Json SideView{{"position", {6.0, 2.0, 0.0}}, {"look_at", {0.0, 0.5, 0.0}}};

    const render::ImageRgba8 FromCamera = LoadCapture(Capture("camera", nullptr));
    const render::ImageRgba8 FromSameView = LoadCapture(Capture("same_view", CameraView));
    const core::Json SideResult = Capture("side", SideView);
    const render::ImageRgba8 FromSide = LoadCapture(SideResult);
    const render::ImageRgba8 FromCameraAgain = LoadCapture(Capture("camera_again", nullptr));

    CHECK(render::CompareGoldenImage(FromSameView, FromCamera).Passed);
    CHECK_FALSE(render::CompareGoldenImage(FromSide, FromCamera).Passed);
    CHECK(render::CompareGoldenImage(FromCameraAgain, FromCamera).Passed);

    const world::TransformComponent CameraAfter = Fixture.GetCameraPose();
    CHECK(CameraAfter.Position == CameraBefore.Position);
    CHECK(CameraAfter.Rotation == CameraBefore.Rotation);
    CHECK_FALSE(Engine.GetViewerCameraInfo().Enabled);

    const core::Result<std::string> Metadata = render::ReadPngCaptureMetadata(SideResult.StringOr("path"));
    REQUIRE(Metadata);
    CHECK(test::ParseJsonText(*Metadata)["view"] == SideView);

    core::Json Restored;
    i32 ErrorCode = 0;
    std::string Error;
    REQUIRE(
        test::InvokeTool(
            Dispatcher,
            "capture_restore",
            {{"path", "capture/side.png"}, {"load_scene", false}},
            Restored,
            ErrorCode,
            Error
        )
    );
    CHECK(std::ranges::any_of(Restored["warnings"].Elements(), [](const core::Json& Warning) {
        const std::string* const Text = Warning.AsString();
        return Text != nullptr && Text->contains("look_at");
    }));

    core::Json Ignored;
    CHECK_FALSE(
        test::InvokeTool(
            Dispatcher,
            "render_capture",
            {{"view", {{"position", {1.0, 1.0, 1.0}}, {"look_at", {1.0, 1.0, 1.0}}}}},
            Ignored,
            ErrorCode,
            Error
        )
    );
    CHECK(Error.find("same point") != std::string::npos);
    CHECK_FALSE(
        test::InvokeTool(
            Dispatcher,
            "render_capture",
            {{"view", {{"position", {1.0, 1.0, 1.0}}}}},
            Ignored,
            ErrorCode,
            Error
        )
    );
    CHECK(Error.find("look_at") != std::string::npos);

    const rhi::ValidationStats Validation = Engine.TryGetRenderer()->GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);
}

TEST_CASE(
    "A capture of the game's camera shows the game UI and one from a chosen view does not",
    "[render][ui][capture]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    ViewCaptureFixture Fixture;
    if (!Fixture.Start(runtime::GraphicsMode::Required)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping UI capture test");
    }
    runtime::Runtime& Engine = Fixture.Engine;
    std::filesystem::create_directories(Fixture.CaptureRoot / "ui");
    std::ofstream(Fixture.CaptureRoot / "ui" / "cover.ui.json", std::ios::binary) << R"({
      "schema_version": 5,
      "screen": "cover",
      "entities": [
        {"name": "cover", "components": {
          "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "100%", "height": "100%"},
          "Panel": {"style": "button"}}}
      ]
    })";
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}}));
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    const world::TransformComponent CameraPose = Fixture.GetCameraPose();

    render::ImageRgba8 WithoutUi;
    REQUIRE(Engine.RenderAndCaptureSettled(WithoutUi));

    REQUIRE(Engine.LoadUiScreen("game://ui/cover.ui.json"));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    render::ImageRgba8 FromCamera;
    render::ImageRgba8 FromView;
    REQUIRE(Engine.RenderAndCaptureSettled(FromCamera));
    REQUIRE(Engine.RenderAndCaptureFromView(FromView, CameraPose));

    CHECK_FALSE(render::CompareGoldenImage(FromCamera, WithoutUi).Passed);
    CHECK(render::CompareGoldenImage(FromView, WithoutUi).Passed);
}

TEST_CASE("A scene extracted to hold still has no object motion", "[render_extract][capture]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ViewCaptureFixture Fixture;
    if (!Fixture.Start(runtime::GraphicsMode::Required)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping hold still test");
    }
    REQUIRE(Fixture.Engine.StepFrames(3) == 3ULL);

    const auto HasMotionHistory = [](const render::RenderObject& Object) {
        return Object.HasPreviousTransform;
    };
    const render::RenderScene Moving = Fixture.Engine.BuildWorldRenderScene({.WaitForAssets = true});
    const render::RenderScene Still = Fixture.Engine.BuildWorldRenderScene({.WaitForAssets = true, .HoldStill = true});
    REQUIRE_FALSE(Moving.Objects.empty());
    CHECK(std::ranges::all_of(Moving.Objects, HasMotionHistory));
    CHECK(Still.Objects.size() == Moving.Objects.size());
    CHECK(std::ranges::none_of(Still.Objects, HasMotionHistory));
}

TEST_CASE("capture_compare takes two captures of one moment and refuses a later one", "[agent][render][capture]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    ViewCaptureFixture Fixture;
    if (!Fixture.Start(runtime::GraphicsMode::Required)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping capture compare test");
    }
    agent::EditorCommandRegistry Commands(Fixture.Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    std::string Error;
    const auto Invoke = [&](std::string_view Method, const core::Json& Params, core::Json& OutResult) {
        i32 ErrorCode = 0;
        return test::InvokeTool(Dispatcher, Method, Params, OutResult, ErrorCode, Error);
    };
    const auto Capture = [&](const std::string& Name) {
        core::Json Result;
        REQUIRE(Invoke("render_capture", {{"path", "capture/" + Name + ".png"}}, Result));
    };
    const auto Compare = [&](const std::string& After, core::Json& OutResult) {
        return Invoke(
            "capture_compare",
            {{"before", "capture/before.png"}, {"after", "capture/" + After + ".png"}, {"path", "capture/sheet.png"}},
            OutResult
        );
    };

    REQUIRE(Fixture.Engine.StepFrames(3) == 3ULL);
    Capture("before");
    Capture("again");
    REQUIRE(Fixture.Engine.PatchTuning("render", core::Json{{"visualization_mode", "BaseColor"}}));
    Capture("mode");
    REQUIRE(Fixture.Engine.PatchTuning("render", core::Json{{"visualization_mode", "Lit"}}));
    REQUIRE(Fixture.Engine.StepFrames(5) == 5ULL);
    Capture("later");

    core::Json Result;
    const bool Same = Compare("again", Result);
    INFO(Error);
    REQUIRE(Same);
    CHECK(Result.StringOr("warning").starts_with("no visible change"));
    CHECK_FALSE(Compare("mode", Result));
    CHECK(Error.find("visualization_mode") != std::string::npos);
    CHECK_FALSE(Compare("later", Result));
    CHECK(Error.find("sim_step frames=3") != std::string::npos);
}
