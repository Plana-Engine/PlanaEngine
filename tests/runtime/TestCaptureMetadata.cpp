#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "Mp4Metadata.h"
#include "RecordingMetadata.h"
#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/BuildInfo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/GoldenImage.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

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
            {"SchemaVersion", 5},
            {"SceneName", "capture"},
            {"Entities",
             {
                 {{"Uuid", std::string{CameraUuidText}},
                  {"Name", "ShotCamera"},
                  {"Components",
                   {{"Transform", {{"Position", {0.0, 1.5, -4.0}}}},
                    {"Camera", {{"IsActive", true}}},
                    {"Projection", {{"FovYDeg", 40.0}}}}}},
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
        return Engine.Initialize(Config).has_value();
    }

    [[nodiscard]] const world::TransformComponent& CameraTransform() {
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(CameraUuidText));
        world::World& WorldRef = Engine.GetWorld();
        auto* Transform = WorldRef.TryGet<world::TransformComponent>(WorldRef.FindEntityByUuid(Id));
        REQUIRE(Transform != nullptr);
        return *Transform;
    }

    void SetCameraPosition(core::WorldPosition64 Position) {
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(CameraUuidText));
        auto Transform = CameraTransform();
        Transform.Position = Position;
        Engine.GetWorld().Set(Engine.GetWorld().FindEntityByUuid(Id), Transform);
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
    const bool IsHash =
        Build.Commit.size() >= 40 && Build.Commit.find_first_not_of("0123456789abcdef") == std::string_view::npos;
    CHECK((IsHash || Build.Commit == "unknown"));
}

TEST_CASE("PNG capture metadata round-trips without touching the pixels", "[runtime][render][capture]") {
    const std::filesystem::path Path = test::MakeUniqueTemporaryPath("plana_capture_meta", ".png");
    const render::ImageRgba8 Image = MakeTestImage();
    const std::string Text = R"({"Scene": "game://scenes/무대.scene.json", "Version": 1})";

    REQUIRE(render::SavePng(Path, Image, Text));
    CHECK(test::ValueOf(render::ReadPngCaptureMetadata(Path)) == Text);

    const core::Result<render::ImageRgba8> Decoded = render::LoadPng(Path);
    REQUIRE(Decoded);
    CHECK(Decoded->Width == Image.Width);
    CHECK(Decoded->Height == Image.Height);
    CHECK(Decoded->Pixels == Image.Pixels);

    REQUIRE(render::SavePng(Path, Image));
    CHECK_FALSE(render::ReadPngCaptureMetadata(Path));
    {
        std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
        Out << "not a png";
    }
    CHECK_FALSE(render::ReadPngCaptureMetadata(Path));

    std::error_code Ec;
    std::filesystem::remove(Path, Ec);
}

TEST_CASE("capture_restore puts the captured camera, Tuning and scene back", "[runtime][agent][capture]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    {
        CaptureSceneFixture Fixture("plana_capture_restore");
        REQUIRE(Fixture.Start());
        agent::EditorCommandRegistry Commands(Fixture.Engine);
        agent::AgentDispatcher Dispatcher(Commands, "test");

        Fixture.SetCameraPosition(core::WorldPosition64{3.0, 2.0, 1.0});
        Invoke(
            Dispatcher,
            "tuning_patch",
            {{"Domain", "render"}, {"Patch", {{"ToneMapper", "Aces"}, {"VisualizationMode", "WorldNormal"}}}}
        );
        Fixture.Engine.StepFrames(3);

        const core::Json Metadata = Fixture.Engine.BuildCaptureMetadata();
        CHECK(Metadata["Version"] == runtime::CaptureMetadataVersion);
        CHECK(Metadata["Build"]["Commit"] == std::string{core::GetBuildInfo().Commit});
        CHECK(Metadata["Scene"] == "engine://scenes/capture.scene.json");
        CHECK(Metadata["GameModule"] == "");
        CHECK(Metadata["SimTick"] == Fixture.Engine.GetStats().SimTicksExecuted);
        CHECK(Metadata["FixedTickHz"] == Fixture.Engine.GetConfig().Project.FixedTickHz);
        REQUIRE(Metadata["Camera"].IsObject());
        CHECK(Metadata["Camera"]["Uuid"] == std::string{CameraUuidText});
        CHECK(Metadata["Camera"]["Name"] == "ShotCamera");
        CHECK(Metadata["Camera"]["Components"]["Transform"]["Position"] == core::Json{3.0, 2.0, 1.0});
        CHECK(Metadata["Camera"]["Components"]["Projection"]["FovYDeg"] == 40.0);
        CHECK(Metadata["Tuning"]["render"]["ToneMapper"] == "Aces");
        CHECK(Metadata["Tuning"]["render"]["VisualizationMode"] == "WorldNormal");
        CHECK(Metadata["Tuning"]["animation"].Contains("LodHalfRateDistanceM"));
        CHECK(Metadata["Tuning"]["render"]["LocalShadowMaxLights"] == 8);

        const std::string PngPath = Fixture.Engine.GetVfs().ResolveMountedWritePath("capture/restore_test.png");
        REQUIRE_FALSE(PngPath.empty());
        REQUIRE(render::SavePng(PngPath, MakeTestImage(), core::ToCanonicalJsonText(Metadata)));

        const core::Json Read = Invoke(Dispatcher, "capture_read", {{"Path", "capture/restore_test.png"}});
        CHECK(Read["Metadata"] == plana::test::ParseJsonText(core::ToCanonicalJsonText(Metadata)));

        Fixture.SetCameraPosition(core::WorldPosition64{-9.0, 0.0, 9.0});
        Invoke(
            Dispatcher,
            "tuning_patch",
            {{"Domain", "render"}, {"Patch", {{"ToneMapper", "Neutral"}, {"VisualizationMode", "Lit"}}}}
        );

        const core::Json Restored = Invoke(Dispatcher, "capture_restore", {{"Path", "capture/restore_test.png"}});
        CHECK(Restored["SceneLoaded"] == true);
        CHECK(Restored["CameraRestored"] == true);
        CHECK(Restored["CameraUuid"] == std::string{CameraUuidText});
        CHECK(Restored["SameCommit"] == true);
        CHECK(Restored["SameConfig"] == true);
        CHECK(Restored["SameTickRate"] == true);
        CHECK(Restored["Warnings"].IsEmpty());

        const core::WorldPosition64 Position = Fixture.CameraTransform().Position;
        CHECK(Position.X == 3.0);
        CHECK(Position.Y == 2.0);
        CHECK(Position.Z == 1.0);
        const auto& Tuning = Fixture.Engine.GetWorld().GetTuning<render_extract::RenderTuningParams>();
        CHECK(Tuning.ToneMapper == render::ToneMapOperator::Aces);
        CHECK(Tuning.VisualizationMode == render::VisualizationMode::WorldNormal);
        CHECK(Fixture.Engine.GetSceneEdits().IsEmpty());

        REQUIRE(render::SavePng(PngPath, MakeTestImage()));
        core::Json Result;
        i32 ErrorCode = 0;
        std::string Error;
        CHECK_FALSE(
            plana::test::InvokeTool(
                Dispatcher,
                "capture_restore",
                {{"Path", "capture/restore_test.png"}},
                Result,
                ErrorCode,
                Error
            )
        );
        CHECK(Error.find("plana_capture") != std::string::npos);
    }
}

TEST_CASE(
    "capture_restore seeks sequences, falls back to the active camera and refuses other metadata versions",
    "[runtime][agent][capture]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    CaptureSceneFixture Fixture("plana_capture_restore_fallbacks");
    REQUIRE(Fixture.Start());
    agent::EditorCommandRegistry Commands(Fixture.Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    world::World& WorldRef = Fixture.Engine.GetWorld();
    constexpr const char* HeldShot = "engine://sequences/held_shot.sequence.json";
    std::filesystem::create_directories(Fixture.TemporaryRoot / "content" / "sequences");
    REQUIRE(Fixture.Engine.GetVfs().WriteTextAtomic(
        HeldShot,
        R"({"SchemaVersion": 1, "Tracks": [{"Name": "Shot", "Type": "Camera", "Keys": [)"
        R"({"TimeSec": 0, "Position": [0, 1.5, -4]}, {"TimeSec": 10, "Position": [0, 1.5, -4]}]}]})"
    ));
    const world::EntityId SequenceEntity = WorldRef.Spawn("Sequence");
    WorldRef.AddOrReplace<world::TransformComponent>(SequenceEntity);
    auto& Player = WorldRef.AddOrReplace<world::SequencePlayerComponent>(SequenceEntity);
    Player.Sequence = core::SequencePath(HeldShot);
    Player.PlayOnStart = true;
    Fixture.Engine.StepFrames(2);

    core::Json Metadata = Fixture.Engine.BuildCaptureMetadata();
    REQUIRE(Metadata["Sequences"].Size() == 1u);
    Metadata["Sequences"].PushBack(core::Json{{"Uuid", 5}});
    Metadata["Camera"]["Uuid"] = "018f3a10-0000-4000-8000-0000000000ff";
    const std::string PngPath = Fixture.Engine.GetVfs().ResolveMountedWritePath("capture/fallback_test.png");
    REQUIRE_FALSE(PngPath.empty());
    REQUIRE(render::SavePng(PngPath, MakeTestImage(), core::ToCanonicalJsonText(Metadata)));

    const core::Json Restored =
        Invoke(Dispatcher, "capture_restore", {{"Path", "capture/fallback_test.png"}, {"LoadScene", false}});
    CHECK(Restored["SceneLoaded"] == false);
    CHECK(Restored["SequencesSeeked"] == 1);
    CHECK(test::ValueOf(Restored["FramesStepped"].AsU32()) >= 1u);
    CHECK(Restored["CameraRestored"] == true);
    CHECK(Restored["CameraUuid"] == std::string{CameraUuidText});
    CHECK(Restored["Warnings"].Size() == 2u);
    const auto* Run = WorldRef.TryGet<world::SequencePlayerRuntimeComponent>(SequenceEntity);
    REQUIRE(Run != nullptr);
    CHECK(Run->Started);
    CHECK_FALSE(Run->Playing);  // held at the captured time

    Metadata["Version"] = runtime::CaptureMetadataVersion + 1;
    REQUIRE(render::SavePng(PngPath, MakeTestImage(), core::ToCanonicalJsonText(Metadata)));
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    CHECK_FALSE(
        plana::test::InvokeTool(
            Dispatcher,
            "capture_restore",
            {{"Path", "capture/fallback_test.png"}, {"LoadScene", false}},
            Result,
            ErrorCode,
            Error
        )
    );
    CHECK(Error.find("not supported") != std::string::npos);
}

TEST_CASE("Clipboard BMP is a bottom-up 24-bit bitmap of the image", "[runtime][platform][capture]") {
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
    const usize Pixels = 54;
    CHECK(std::vector<u8>(Bmp.begin() + Pixels, Bmp.begin() + Pixels + 6) == std::vector<u8>{255, 0, 0, 255, 255, 255});
    CHECK(
        std::vector<u8>(Bmp.begin() + Pixels + 8, Bmp.begin() + Pixels + 14) == std::vector<u8>{0, 0, 255, 0, 255, 0}
    );

    CHECK(platform::EncodeBmpRgb24(3, 2, Rgba).empty());

    platform::Platform Headless;
    REQUIRE(Headless.Initialize(platform::PlatformConfig{}));
    CHECK_FALSE(Headless.CopyImageToClipboard(2, 2, Rgba));
    CHECK_FALSE(Headless.ConsumeScreenshotKeyPress());
    Headless.Shutdown();
}

TEST_CASE("A recording tells any of its moments and plays again", "[runtime][agent][capture]") {
    CaptureSceneFixture Fixture("plana_recording_metadata");
    REQUIRE(Fixture.Start());
    agent::EditorCommandRegistry Commands(Fixture.Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    world::World& WorldRef = Fixture.Engine.GetWorld();
    const world::EntityId Crate = WorldRef.Spawn("Crate");
    WorldRef.AddOrReplace<world::TransformComponent>(Crate, world::TransformComponent{.Position = {5.0, 0.0, 0.0}});
    const world::EntityId Rock = WorldRef.Spawn("Rock");
    WorldRef.AddOrReplace<world::TransformComponent>(Rock);
    Fixture.Engine.StepFrames(2);

    constexpr u32 FramesPerSec = 20;
    agent::RecordingMetadata Recorded(Fixture.Engine, FramesPerSec);
    for (u32 Frame = 0; Frame < 10u; ++Frame) {
        Fixture.SetCameraPosition({static_cast<f64>(Frame), 1.5, -4.0});
        if (Frame == 5u) {
            WorldRef.Set(Crate, world::TransformComponent{.Position = {5.0, 3.0, 0.0}});
            PLANA_LOG_WARN("the crate jumped");
        }
        Fixture.Engine.StepFrames(1);
        Recorded.AddFrame(Frame, Frame == 9u);
    }
    const std::string Text = core::ToCanonicalJsonText(Recorded.Build());
    const std::filesystem::path Video = Fixture.Engine.GetVfs().ResolveMountedWritePath("capture/recording_test.mp4");
    std::filesystem::create_directories(Video.parent_path());
    std::ofstream(Video, std::ios::binary) << std::string_view(
        "\0\0\0\x0C"
        "ftypisom",
        12
    );
    CHECK_FALSE(agent::ReadMp4CaptureMetadata(Video));
    REQUIRE(agent::AppendMp4CaptureMetadata(Video, Text));
    CHECK(test::ValueOf(agent::ReadMp4CaptureMetadata(Video)) == Text);

    const auto Read = [&](f64 AtSec) {
        return Invoke(
            Dispatcher,
            "capture_read",
            {{"Path", "capture/recording_test.mp4"}, {"AtSec", AtSec}}
        )["Metadata"];
    };
    const core::Json Early = Read(0.11);
    CHECK(Early["AtSec"] == 0.1);
    CHECK(Early["Camera"]["Components"]["Transform"]["Position"] == core::Json{2.0, 1.5, -4.0});
    const auto CrateIn = [](const core::Json& Moment) {
        for (const core::Json& Entity : Moment["Entities"].Elements()) {
            if (Entity.StringOr("Name") == "Crate") {
                return Entity["Position"];
            }
        }
        return core::Json();
    };
    CHECK(CrateIn(Early) == core::Json{5.0, 0.0, 0.0});
    const core::Json Late = Read(99.0);
    CHECK(CrateIn(Late) == core::Json{5.0, 3.0, 0.0});
    CHECK(Late["Entities"].Size() == 2u);
    CHECK(Late["Recording"]["Moments"] == 6);
    const core::Json& Log = Late["Recording"]["Log"];
    REQUIRE(Log.Size() == 1u);
    CHECK(Log[usize{0}]["Message"] == "the crate jumped");
    CHECK(Log[usize{0}]["AtSec"] == 0.25);

    Invoke(
        Dispatcher,
        "capture_restore",
        {{"Path", "capture/recording_test.mp4"}, {"AtSec", 0.2}, {"LoadScene", false}}
    );
    CHECK(Fixture.CameraTransform().Position.X == 4.0);

    const core::Json Played =
        Invoke(Dispatcher, "replay_play", {{"Path", "capture/recording_test.mp4"}, {"RunToEnd", true}});
    CHECK(Played["TickCount"] == 12);
    CHECK(Played["Status"]["Phase"] == "finished");
}
