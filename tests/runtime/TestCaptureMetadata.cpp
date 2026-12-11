#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/World.h"

// Capture metadata (ARCHITECTURE 3.6): every capture PNG carries the info an agent needs to put the same view back
// (capture_read / capture_restore).

namespace {

using namespace plana;

constexpr std::string_view CameraUuidText = "018f3a10-0000-4000-8000-0000000000d1";

render::ImageRgba8 MakeTestImage() {
    render::ImageRgba8 Image{};
    Image.Width = 4;
    Image.Height = 2;
    Image.Pixels.resize(static_cast<usize>(Image.Width) * Image.Height * 4ULL);
    for (usize Index = 0; Index < Image.Pixels.size(); ++Index) {
        Image.Pixels[Index] = static_cast<u8>((Index * 37U) & 0xFFU);
    }
    for (usize Px = 0; Px < static_cast<usize>(Image.Width) * Image.Height; ++Px) {
        Image.Pixels[(Px * 4) + 3] = 255;
    }
    return Image;
}

struct CaptureSceneFixture {
    std::filesystem::path TemporaryRoot;
    runtime::Runtime Engine;

    explicit CaptureSceneFixture(const char* TemporaryName)
        : TemporaryRoot(test::MakeUniqueTemporaryPath(TemporaryName)) {
        std::error_code Ec;
        std::filesystem::remove_all(TemporaryRoot, Ec);
        std::filesystem::create_directories(TemporaryRoot / "content" / "scenes", Ec);
        const core::Json SceneJson = {
            {"schema_version", 5},
            {"scene_name", "capture"},
            {"entities",
             {
                 {{"uuid", std::string{CameraUuidText}},
                  {"name", "ShotCamera"},
                  {"components",
                   {{"Transform", {{"position", {0.0, 1.5, -4.0}}}},
                    {"Camera", {{"is_active", true}}},
                    {"Projection", {{"fov_y_deg", 40.0}}}}}},
             }},
        };
        std::ofstream Out(TemporaryRoot / "content" / "scenes" / "capture.scene.json");
        Out << core::ToCanonicalJsonText(SceneJson);
    }

    ~CaptureSceneFixture() {
        Engine.Shutdown();
        std::error_code Ec;
        std::filesystem::remove_all(TemporaryRoot, Ec);
    }

    CaptureSceneFixture(const CaptureSceneFixture&) = delete;
    CaptureSceneFixture& operator=(const CaptureSceneFixture&) = delete;
    CaptureSceneFixture(CaptureSceneFixture&&) = delete;
    CaptureSceneFixture& operator=(CaptureSceneFixture&&) = delete;

    [[nodiscard]] bool Start() {
        runtime::RuntimeConfig Config{};
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        Config.ContentRootDirectory = (TemporaryRoot / "content").generic_string();
        Config.CaptureDirectory = (TemporaryRoot / "captures").generic_string();
        Config.InitialScenePath = "engine://scenes/capture.scene.json";
        Config.DeterministicClock = true;
        return Engine.Initialize(Config);
    }

    [[nodiscard]] world::TransformComponent& CameraTransform() {
        core::Uuid Id{};
        REQUIRE(core::Uuid::TryParse(CameraUuidText, Id));
        world::World& WorldRef = Engine.GetWorld();
        auto* Transform = WorldRef.TryGet<world::TransformComponent>(WorldRef.FindEntityByUuid(Id));
        REQUIRE(Transform != nullptr);
        return *Transform;
    }
};

core::Json Invoke(agent::AgentDispatcher& Dispatcher, std::string_view Method, const core::Json& Params) {
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    const bool Ok = plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error);
    INFO(Method << " -> " << Error);
    REQUIRE(Ok);
    return Result;
}

}  // namespace

TEST_CASE("Build info names a commit and the build configuration", "[runtime][core][capture]") {
    const core::BuildInfo Build = core::GetBuildInfo();
    CHECK_FALSE(Build.Commit.empty());
    CHECK_FALSE(Build.Config.empty());
    // A full lowercase hex git hash, or "unknown" when the build had no git checkout.
    const bool IsHash =
        Build.Commit.size() >= 40 && Build.Commit.find_first_not_of("0123456789abcdef") == std::string_view::npos;
    CHECK((IsHash || Build.Commit == "unknown"));
}

TEST_CASE("PNG capture metadata round-trips without touching the pixels", "[runtime][render][capture]") {
    const std::filesystem::path Path = test::MakeUniqueTemporaryPath("plana_capture_meta", ".png");
    const render::ImageRgba8 Image = MakeTestImage();
    // UTF-8 (Korean scene name) must survive: the chunk is iTXt, not Latin-1 tEXt.
    const std::string Text = R"({"scene": "game://scenes/무대.scene.json", "version": 1})";

    REQUIRE(render::SavePng(Path, Image, Text));
    std::string ReadBack;
    REQUIRE(render::ReadPngCaptureMetadata(Path, ReadBack));
    CHECK(ReadBack == Text);

    render::ImageRgba8 Decoded{};
    REQUIRE(render::LoadPng(Path, Decoded));
    CHECK(Decoded.Width == Image.Width);
    CHECK(Decoded.Height == Image.Height);
    CHECK(Decoded.Pixels == Image.Pixels);

    // A PNG without metadata, and a file that is not a PNG, report none.
    REQUIRE(render::SavePng(Path, Image));
    CHECK_FALSE(render::ReadPngCaptureMetadata(Path, ReadBack));
    CHECK(ReadBack.empty());
    {
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        Out << "not a png";
    }
    CHECK_FALSE(render::ReadPngCaptureMetadata(Path, ReadBack));

    std::error_code Ec;
    std::filesystem::remove(Path, Ec);
}

TEST_CASE("capture_restore puts the captured camera, Tuning and scene back", "[runtime][agent][capture]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        CaptureSceneFixture Fixture("plana_capture_restore");
        REQUIRE(Fixture.Start());
        agent::AgentDispatcher Dispatcher(Fixture.Engine);

        // The view at capture time: camera moved off its scene position, Aces tone mapper, normals visualization mode.
        Fixture.CameraTransform().Position = core::WorldPosition64{3.0, 2.0, 1.0};
        (void)Invoke(
            Dispatcher,
            "tuning_patch",
            {{"domain", "render"}, {"patch", {{"tone_mapper", "Aces"}, {"visualization_mode", "WorldNormal"}}}}
        );
        (void)Fixture.Engine.StepFrames(3);

        const core::Json Metadata = Fixture.Engine.BuildCaptureMetadata();
        CHECK(Metadata["version"] == runtime::CaptureMetadataVersion);
        CHECK(Metadata["build"]["commit"] == std::string{core::GetBuildInfo().Commit});
        CHECK(Metadata["scene"] == "engine://scenes/capture.scene.json");
        // No game attached: the game name is empty (with a game it is IGameModule::GetName()).
        CHECK(Metadata["game_module"] == "");
        CHECK(Metadata["sim_tick"] == Fixture.Engine.GetStats().SimTicksExecuted);
        CHECK(Metadata["fixed_tick_hz"] == Fixture.Engine.GetConfig().Project.FixedTickHz);
        REQUIRE(Metadata["camera"].IsObject());
        CHECK(Metadata["camera"]["uuid"] == std::string{CameraUuidText});
        CHECK(Metadata["camera"]["name"] == "ShotCamera");
        CHECK(Metadata["camera"]["components"]["Transform"]["position"] == core::Json{3.0, 2.0, 1.0});
        CHECK(Metadata["camera"]["components"]["Projection"]["fov_y_deg"] == 40.0);
        CHECK(Metadata["tuning"]["render"]["tone_mapper"] == "Aces");
        CHECK(Metadata["tuning"]["render"]["visualization_mode"] == "WorldNormal");
        CHECK(Metadata["tuning"]["engine"].Contains("camera_move_speed"));
        CHECK(Metadata["tuning"]["render"]["quality"] == "High");
        CHECK(Metadata["tuning"]["render_quality"]["local_shadow_max_lights"].AsI64().value_or(0) == 8);

        const std::string PngPath = Fixture.Engine.GetVfs().ResolveMountedWritePath("captures/restore_test.png");
        REQUIRE_FALSE(PngPath.empty());
        REQUIRE(render::SavePng(PngPath, MakeTestImage(), core::ToCanonicalJsonText(Metadata)));

        const core::Json Read = Invoke(Dispatcher, "capture_read", {{"path", "captures/restore_test.png"}});
        // The PNG holds canonical text, which writes f32 values in their shortest form (0.1f as 0.1).
        CHECK(Read["metadata"] == plana::test::ParseJsonText(core::ToCanonicalJsonText(Metadata)));

        // Move away: camera elsewhere and Tuning back to defaults.
        Fixture.CameraTransform().Position = core::WorldPosition64{-9.0, 0.0, 9.0};
        (void)Invoke(
            Dispatcher,
            "tuning_patch",
            {{"domain", "render"}, {"patch", {{"tone_mapper", "Neutral"}, {"visualization_mode", "Lit"}}}}
        );

        const core::Json Restored = Invoke(Dispatcher, "capture_restore", {{"path", "captures/restore_test.png"}});
        CHECK(Restored["scene_loaded"] == true);
        CHECK(Restored["camera_restored"] == true);
        CHECK(Restored["camera_uuid"] == std::string{CameraUuidText});
        CHECK(Restored["same_commit"] == true);
        CHECK(Restored["same_config"] == true);
        CHECK(Restored["same_tick_rate"] == true);
        CHECK(Restored["warnings"].IsEmpty());

        const core::WorldPosition64 Position = Fixture.CameraTransform().Position;
        CHECK(Position.X == 3.0);
        CHECK(Position.Y == 2.0);
        CHECK(Position.Z == 1.0);
        const runtime::RenderTuningParams& Tuning = Fixture.Engine.GetRenderTuning().GetParams();
        CHECK(Tuning.ToneMapper == render::ToneMapOperator::Aces);
        CHECK(Tuning.VisualizationMode == render::VisualizationMode::WorldNormal);
        // A restored view is live state: scene_save must not pick it up.
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        // A PNG without metadata is refused with a clear error.
        REQUIRE(render::SavePng(PngPath, MakeTestImage()));
        core::Json Result;
        i32 ErrorCode = 0;
        std::string Error;
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "capture_restore",
                {{"path", "captures/restore_test.png"}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Error.find("plana_capture") != std::string::npos);
    }
}

TEST_CASE(
    "capture_restore seeks timelines, falls back to the active camera and refuses other metadata versions",
    "[runtime][agent][capture]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    CaptureSceneFixture Fixture("plana_capture_restore_fallbacks");
    REQUIRE(Fixture.Start());
    agent::AgentDispatcher Dispatcher(Fixture.Engine);
    world::World& WorldRef = Fixture.Engine.GetWorld();
    const world::EntityId TimelineEntity = WorldRef.Spawn("Timeline");
    WorldRef.AddOrReplace<world::TimelineComponent>(TimelineEntity).Playing = true;
    (void)Fixture.Engine.StepFrames(2);

    // The captured camera is gone (another uuid) and one timelines entry is malformed.
    core::Json Metadata = Fixture.Engine.BuildCaptureMetadata();
    REQUIRE(Metadata["timelines"].Size() == 1u);
    Metadata["timelines"].PushBack(core::Json{{"uuid", 5}});
    Metadata["camera"]["uuid"] = "018f3a10-0000-4000-8000-0000000000ff";
    const std::string PngPath = Fixture.Engine.GetVfs().ResolveMountedWritePath("captures/fallback_test.png");
    REQUIRE_FALSE(PngPath.empty());
    REQUIRE(render::SavePng(PngPath, MakeTestImage(), core::ToCanonicalJsonText(Metadata)));

    const core::Json Restored =
        Invoke(Dispatcher, "capture_restore", {{"path", "captures/fallback_test.png"}, {"load_scene", false}});
    CHECK(Restored["scene_loaded"] == false);
    CHECK(Restored["timelines_seeked"] == 1);
    CHECK(Restored["frames_stepped"].AsU32().value_or(0u) >= 1u);
    // The scene's active camera takes the captured view instead.
    CHECK(Restored["camera_restored"] == true);
    CHECK(Restored["camera_uuid"] == std::string{CameraUuidText});
    CHECK(Restored["warnings"].Size() == 2u);
    const auto* Timeline = WorldRef.TryGet<world::TimelineComponent>(TimelineEntity);
    REQUIRE(Timeline != nullptr);
    CHECK_FALSE(Timeline->Playing);  // held at the captured time

    // Metadata of another format version is refused.
    Metadata["version"] = runtime::CaptureMetadataVersion + 1;
    REQUIRE(render::SavePng(PngPath, MakeTestImage(), core::ToCanonicalJsonText(Metadata)));
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    CHECK_FALSE(
        plana::test::InvokeTool(
            Dispatcher,
            "capture_restore",
            {{"path", "captures/fallback_test.png"}, {"load_scene", false}},
            Result,
            ErrorCode,
            Error
        )
    );
    CHECK(Error.find("not supported") != std::string::npos);
}

TEST_CASE("Clipboard BMP is a bottom-up 24-bit bitmap of the image", "[runtime][platform][capture]") {
    // 2x2: top row red, green; bottom row blue, white. Rows are padded to 4 bytes (2 px * 3 = 6 -> 8).
    const std::vector<u8> Rgba{
        255,
        0,
        0,
        255,
        0,
        255,
        0,
        255,  // top
        0,
        0,
        255,
        255,
        255,
        255,
        255,
        255,  // bottom
    };
    const std::vector<u8> Bmp = platform::EncodeBmpRgb24(2, 2, Rgba);
    REQUIRE(Bmp.size() == 14U + 40U + 16U);
    CHECK(Bmp[0] == 'B');
    CHECK(Bmp[1] == 'M');
    CHECK(Bmp[28] == 24);  // bits per pixel
    // First stored row is the bottom one, in BGR order.
    const usize Pixels = 54;
    CHECK(std::vector<u8>(Bmp.begin() + Pixels, Bmp.begin() + Pixels + 6) == std::vector<u8>{255, 0, 0, 255, 255, 255});
    CHECK(
        std::vector<u8>(Bmp.begin() + Pixels + 8, Bmp.begin() + Pixels + 14) == std::vector<u8>{0, 0, 255, 0, 255, 0}
    );

    CHECK(platform::EncodeBmpRgb24(3, 2, Rgba).empty());

    // Headless platforms have no clipboard and report it instead of crashing.
    platform::Platform Headless;
    REQUIRE(Headless.Initialize(platform::PlatformConfig{}));
    CHECK_FALSE(Headless.CopyImageToClipboard(2, 2, Rgba));
    CHECK_FALSE(Headless.ConsumeScreenshotKeyPress());
    Headless.Shutdown();
}
