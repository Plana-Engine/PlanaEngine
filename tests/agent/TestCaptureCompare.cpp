#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

struct CompareFixture {
    std::filesystem::path CaptureRoot = test::MakeUniqueTemporaryPath("plana_capture_compare");
    runtime::Runtime Engine;

    CompareFixture() {
        runtime::RuntimeConfig Config{};
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        Config.ContentRootDirectory = test::GetContentDirectory().string();
        Config.CaptureDirectory = CaptureRoot.generic_string();
        REQUIRE(Engine.Initialize(Config));
    }
    CompareFixture(const CompareFixture&) = delete;
    CompareFixture& operator=(const CompareFixture&) = delete;
    CompareFixture(CompareFixture&&) = delete;
    CompareFixture& operator=(CompareFixture&&) = delete;
    ~CompareFixture() {
        Engine.Shutdown();
        std::error_code Ec;
        std::filesystem::remove_all(CaptureRoot, Ec);
    }

    void Save(const std::string& Path, const render::ImageRgba8& Image, const core::Json& Metadata) {
        const std::string Physical = Engine.GetVfs().ResolveMountedWritePath(Path);
        REQUIRE_FALSE(Physical.empty());
        REQUIRE(render::SavePng(Physical, Image, core::ToCanonicalJsonText(Metadata)));
    }

    struct Compared {
        bool Done = false;
        core::Json Result;
        std::string Error;
    };
    [[nodiscard]] Compared Compare(std::string_view OutputPath = "capture/sheet.png") {
        agent::EditorCommandRegistry Commands(Engine);
        agent::AgentDispatcher Dispatcher(Commands, "test");
        Compared Out;
        i32 ErrorCode = 0;
        Out.Done = test::InvokeTool(
            Dispatcher,
            "capture_compare",
            {{"Before", "capture/before.png"}, {"After", "capture/after.png"}, {"Path", OutputPath}},
            Out.Result,
            ErrorCode,
            Out.Error
        );
        return Out;
    }
};

[[nodiscard]] render::ImageRgba8 GrayImage(u32 Width, u32 Height) {
    render::ImageRgba8 Image{.Width = Width, .Height = Height};
    Image.Pixels.resize(static_cast<usize>(Width) * Height * 4u, 100u);
    return Image;
}

[[nodiscard]] core::Json CaptureMetadata() {
    return core::Json{
        {"Version", runtime::CaptureMetadataVersion},
        {"Scene", "engine://scenes/sandbox.scene.json"},
        {"FixedTickHz", 60},
        {"TimeSec", 1.0},
        {"Sequences", core::Json::MakeArray()},
        {"Tuning", {{"render", {{"VisualizationMode", "Lit"}, {"BloomIntensity", 0.5}}}}},
        {"DrawnCamera",
         {
             {"Position", {0.0, 1.5, 4.0}},
             {"Forward", {0.0, 0.0, -1.0}},
             {"Up", {0.0, 1.0, 0.0}},
             {"Orthographic", false},
             {"FovYDeg", 40.0},
         }},
    };
}

}  // namespace

TEST_CASE("capture_compare shows the changed part before, after and as a difference", "[agent][capture]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    CompareFixture Fixture;
    const render::ImageRgba8 Before = GrayImage(160, 80);
    render::ImageRgba8 After = Before;
    for (u32 Y = 30; Y < 40; ++Y) {
        for (u32 X = 100; X < 120; ++X) {
            After.Pixels[(static_cast<usize>(Y) * After.Width + X) * 4u] = 200u;
        }
    }
    core::Json AfterMetadata = CaptureMetadata();
    AfterMetadata["Tuning"]["render"]["BloomIntensity"] = 0.8;
    Fixture.Save("capture/before.png", Before, CaptureMetadata());
    Fixture.Save("capture/after.png", After, AfterMetadata);

    const CompareFixture::Compared Compared = Fixture.Compare();
    INFO(Compared.Error);
    REQUIRE(Compared.Done);
    CHECK_FALSE(Compared.Result.Contains("Warning"));
    CHECK(Compared.Result["ChangedPixelRatio"] == 200.0 / (160.0 * 80.0));
    CHECK(Compared.Result["ChangedSettings"].Size() == 1u);
    CHECK(Compared.Result["ChangedSettings"]["Tuning.render.BloomIntensity"]["After"] == 0.8);

    const core::Json& Shown = Compared.Result["ShownPart"];
    const u32 ShownX = test::ValueOf(Shown["X"].AsU32());
    const u32 ShownY = test::ValueOf(Shown["Y"].AsU32());
    const u32 ShownWidth = test::ValueOf(Shown["Width"].AsU32());
    const u32 ShownHeight = test::ValueOf(Shown["Height"].AsU32());
    CHECK(ShownX <= 100u);
    CHECK(ShownX + ShownWidth >= 120u);
    CHECK(ShownY <= 30u);
    CHECK(ShownY + ShownHeight >= 40u);

    const core::Result<render::ImageRgba8> Sheet = render::LoadPng(Compared.Result.StringOr("Path"));
    REQUIRE(Sheet);
    REQUIRE(Sheet->Width == ShownWidth * 3u + 16u);
    REQUIRE(Sheet->Height == ShownHeight);
    const auto RedAt = [&](u32 Cell) {
        const u32 X = Cell * (ShownWidth + 8u) + (110u - ShownX);
        return Sheet->Pixels[(static_cast<usize>(35u - ShownY) * Sheet->Width + X) * 4u];
    };
    CHECK(RedAt(0) == 100u);
    CHECK(RedAt(1) == 200u);
    CHECK(RedAt(2) == 255u);
}

TEST_CASE("capture_compare says when the edit changed nothing in the picture", "[agent][capture]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    CompareFixture Fixture;
    Fixture.Save("capture/before.png", GrayImage(64, 32), CaptureMetadata());
    Fixture.Save("capture/after.png", GrayImage(64, 32), CaptureMetadata());
    const CompareFixture::Compared Compared = Fixture.Compare();
    REQUIRE(Compared.Done);
    CHECK(Compared.Result.StringOr("Warning").starts_with("no visible change"));
    CHECK_FALSE(Fixture.Compare("capture/before.png").Done);
}

TEST_CASE("capture_compare refuses captures that differ in more than the edit", "[agent][capture]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    CompareFixture Fixture;
    Fixture.Save("capture/before.png", GrayImage(64, 32), CaptureMetadata());
    core::Json Changed = CaptureMetadata();
    render::ImageRgba8 Image = GrayImage(64, 32);
    std::string Expected;
    SECTION("scene") {
        Changed["Scene"] = "engine://scenes/lookdev_day.scene.json";
        Expected = "- Scene: ";
    }
    SECTION("game time, with the steps back to it") {
        Changed["TimeSec"] = 1.5;
        Expected = "sim_step Frames=60";
    }
    SECTION("camera") {
        Changed["DrawnCamera"]["Position"] = {0.0, 1.5, 4.1};
        Expected = "- camera: ";
    }
    SECTION("a chosen view, which leaves out the UI") {
        Changed["View"] = {{"Position", {0.0, 1.5, 4.0}}, {"LookAt", {0.0, 1.5, 0.0}}};
        Expected = "- camera: ";
    }
    SECTION("visualization mode") {
        Changed["Tuning"]["render"]["VisualizationMode"] = "Wireframe";
        Expected = "- VisualizationMode: ";
    }
    SECTION("image size") {
        Image = GrayImage(64, 40);
        Expected = "- image size: 64x32 vs 64x40";
    }
    SECTION("a capture without its game time and camera") {
        Changed.Erase("TimeSec");
        Changed["DrawnCamera"] = nullptr;
        Expected = "take it again with render_capture";
    }
    Fixture.Save("capture/after.png", Image, Changed);
    const CompareFixture::Compared Compared = Fixture.Compare();
    INFO(Compared.Error);
    CHECK_FALSE(Compared.Done);
    CHECK(Compared.Error.find(Expected) != std::string::npos);
}

TEST_CASE("capture_compare does not call a small change an edit that was not applied", "[agent][capture]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    CompareFixture Fixture;
    const render::ImageRgba8 Before = GrayImage(64, 32);
    render::ImageRgba8 After = Before;
    for (usize Pixel = 0; Pixel < After.Pixels.size(); Pixel += 4u) {
        for (usize Channel = 0; Channel < 3u; ++Channel) {
            After.Pixels[Pixel + Channel] = 105u;
        }
    }
    Fixture.Save("capture/before.png", Before, CaptureMetadata());
    Fixture.Save("capture/after.png", After, CaptureMetadata());

    const CompareFixture::Compared Compared = Fixture.Compare();
    INFO(Compared.Error);
    REQUIRE(Compared.Done);
    REQUIRE(test::ValueOf(Compared.Result["Rmse"].AsF64()) > 0.0);
    CHECK_FALSE(Compared.Result.StringOr("Warning").contains("did not reach this picture"));
}
