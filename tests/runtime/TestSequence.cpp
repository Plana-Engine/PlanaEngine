#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <numbers>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/ClipChannels.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/gameplay/GameState.h"
#include "plana/gameplay/Player.h"
#include "plana/runtime/Runtime.h"
#include "plana/runtime/SequenceFormat.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/AudioCooker.h"
#endif

namespace {

using namespace plana;

constexpr const char* ClipPath = "engine://test_sequence/stage_clip";
constexpr const char* StagePath = "game://sequences/stage.sequence.json";
constexpr f32 CutTime = 2.0f;

void AddChannel(
    asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    const char* TargetName,
    const std::vector<f32>& Times,
    const std::vector<f32>& Values
) {
    asset::AnimationChannelBinaryDescription Channel{};
    Channel.TargetProperty = Property;
    Channel.Interpolation = asset::AnimationInterpolation::Linear;
    Channel.SampleCount = static_cast<u32>(Times.size());
    Channel.ValueArity = static_cast<u16>(Values.size() / Times.size());
    Channel.FirstTimeIndex = static_cast<u32>(Clip.KeyframeTimes.size());
    Channel.FirstValueIndex = static_cast<u32>(Clip.KeyframeValues.size());
    Channel.ChannelFlags = asset::AnimationChannelFlags::HasTargetName;
    Channel.TargetNameIndex = static_cast<u16>(Clip.ChannelTargetNames.size());
    Clip.ChannelTargetNames.emplace_back(TargetName);
    Clip.KeyframeTimes.insert(Clip.KeyframeTimes.end(), Times.begin(), Times.end());
    Clip.KeyframeValues.insert(Clip.KeyframeValues.end(), Values.begin(), Values.end());
    Clip.Channels.push_back(Channel);
}

[[nodiscard]] asset::AnimationAssetData MakeStageClip() {
    asset::AnimationAssetData Clip{};
    Clip.LogicalPath = ClipPath;
    Clip.ClipName = "stage_clip";
    Clip.DurationSec = 4.0f;
    const auto Orbit = [](f32 Yaw, f32 Fov) {
        return std::array<f32, 8>{0.0f, 1.0f, 0.0f, 0.0f, Yaw, 0.0f, 3.0f, Fov};
    };
    std::vector<f32> Values;
    for (const auto& Key : {Orbit(0.0f, 30.0f), Orbit(0.5f, 40.0f), Orbit(1.5f, 40.0f), Orbit(1.5f, 40.0f)}) {
        Values.insert(Values.end(), Key.begin(), Key.end());
    }
    AddChannel(Clip, asset::AnimationTargetProperty::CameraOrbit, "camera", {0.0f, CutTime, CutTime, 4.0f}, Values);
    AddChannel(
        Clip,
        asset::AnimationTargetProperty::EntityField,
        "DirectionalLight.Color",
        {0.0f, 4.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f}
    );
    const core::Quat Down = core::RotationFacing(-core::Axis::Up);
    AddChannel(
        Clip,
        asset::AnimationTargetProperty::EntityField,
        "Transform.Rotation",
        {0.0f, 4.0f},
        {Down.w, Down.x, Down.y, Down.z, Down.w, Down.x, Down.y, Down.z}
    );
    Clip.CutTimes = {CutTime};
    return Clip;
}

// The stage sequence's tracks: the clip's camera and sun, plus Extra (more track objects, comma-led).
[[nodiscard]] std::string StageSequence(std::string_view Extra = {}) {
    return std::string(R"({"SchemaVersion": 1, "Tracks": [)") +
        R"({"Name": "Camera", "Type": "Camera", "Clip": "engine://test_sequence/stage_clip"},)" +
        R"({"Name": "Sun", "Type": "Light", "Clip": "engine://test_sequence/stage_clip"})" + std::string(Extra) + "]}";
}

struct Stage {
    test::ScopedTemporaryDirectory GameRoot{"plana_sequence_test"};
    runtime::Runtime Engine;
    world::EntityId Player{};
    world::EntityId Camera{};
    world::EntityId Sun{};

    Stage(const Stage&) = delete;
    Stage& operator=(const Stage&) = delete;
    explicit Stage(
        std::string_view SequenceText = StageSequence(),
        bool PlayOnStart = true,
        std::string_view ContentRoot = {},
        asset::AnimationAssetData Clip = MakeStageClip()
    ) {
        std::filesystem::copy(
            test::GetTestGameContentDirectory() / "audio",
            GameRoot.Path / "audio",
            std::filesystem::copy_options::recursive
        );
        WriteSequence(StagePath, SequenceText);
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-sequence-test");
        Config.GameContentRootDirectory = GameRoot.Path.generic_string();
        if (!ContentRoot.empty()) {
            Config.ContentRootDirectory = std::string(ContentRoot);
        }
        REQUIRE(Engine.Initialize(Config));
        Engine.GetAssetManager().RegisterMemoryAnimation(ClipPath, std::move(Clip));
        world::World& World = Engine.GetWorld();
        Camera = World.Spawn("TimelineCamera");
        World.AddOrReplace<world::TransformComponent>(Camera);
        World.AddOrReplace<world::CameraComponent>(Camera);
        World.AddOrReplace<world::ProjectionComponent>(Camera);
        Sun = World.Spawn("TimelineSun");
        World.AddOrReplace<world::TransformComponent>(Sun);
        World.AddOrReplace<world::DirectionalLightComponent>(Sun);
        Player = World.Spawn("Sequence");
        World.AddOrReplace<world::TransformComponent>(Player);
        auto& Sequence = World.AddOrReplace<world::SequencePlayerComponent>(Player);
        Sequence.Sequence = core::SequencePath(StagePath);
        Sequence.Bindings.emplace("Camera"_id, World.MakeRef(Camera));
        Sequence.Bindings.emplace("Sun"_id, World.MakeRef(Sun));
        Sequence.PlayOnStart = PlayOnStart;
    }
    ~Stage() {
        Engine.Shutdown();
    }

    void WriteSequence(std::string_view Path, std::string_view Text) const {
        const std::filesystem::path File = GameRoot.Path / std::string(Path.substr(std::string_view("game://").size()));
        std::filesystem::create_directories(File.parent_path());
        std::ofstream(File) << Text;
    }

    [[nodiscard]] world::SequencePlayerComponent& GetPlayer() {
        auto* Found = Engine.GetWorld().TryGet<world::SequencePlayerComponent>(Player);
        REQUIRE(Found != nullptr);
        return *Found;
    }

    [[nodiscard]] const world::SequencePlayerRuntimeComponent& GetRun() {
        const auto* Run = Engine.GetWorld().TryGet<world::SequencePlayerRuntimeComponent>(Player);
        REQUIRE(Run != nullptr);
        return *Run;
    }

    [[nodiscard]] const world::DirectionalLightRuntimeComponent& GetKeyedSun() {
        const auto* Light = Engine.GetWorld().TryGet<world::DirectionalLightRuntimeComponent>(Sun);
        REQUIRE(Light != nullptr);
        return *Light;
    }

    void Play(std::optional<f32> TimeSec, bool Paused = false) {
        world::World& World = Engine.GetWorld();
        World.SendRequest(
            world::SequencePlayRequest{.Target = World.MakeRef(Player), .TimeSec = TimeSec, .Paused = Paused}
        );
    }

    [[nodiscard]] core::Vec3 CameraPosition() {
        const auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(Camera);
        REQUIRE(Transform != nullptr);
        return Transform->Position.ToCameraRelative(core::WorldPosition64{});
    }

    [[nodiscard]] usize FinishedMessages() {
        return Engine.GetWorld().ReadMessages<world::SequenceFinishedMessage>().size();
    }
};

[[nodiscard]] core::Vec3 ExpectedOrbitPosition(f32 Yaw) {
    return core::Vec3{0.0f, 1.0f, 0.0f} + (glm::angleAxis(Yaw, core::Axis::Up) * (core::Axis::Forward * 3.0f));
}

[[nodiscard]] core::Result<runtime::SequenceDescription> ParseSequence(std::string_view Text) {
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    REQUIRE(Root.has_value());
    return runtime::SequenceFormat::Parse(test::ValueOf(Root), "test.sequence.json");
}

void CheckRefused(std::string_view Tracks, std::string_view Reason) {
    const core::Result<runtime::SequenceDescription> Parsed =
        ParseSequence(std::string(R"({"SchemaVersion": 1, "Tracks": [)") + std::string(Tracks) + "]}");
    INFO(Tracks);
    REQUIRE_FALSE(Parsed);
    CHECK_THAT(Parsed.error().Message, Catch::Matchers::ContainsSubstring(std::string(Reason)));
}

[[nodiscard]] runtime::RuntimeConfig MakeRestartConfig(const std::filesystem::path& GameRoot) {
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-sequence-restart", "engine://scenes/default_sandbox.scene.json");
    Config.GameContentRootDirectory = GameRoot.generic_string();
    return Config;
}

// By name, because a rebuilt world has new entity ids.
[[nodiscard]] const world::SequencePlayerRuntimeComponent& RunOf(runtime::Runtime& Engine) {
    const world::World& World = Engine.GetWorld();
    const auto* const Run = World.TryGet<world::SequencePlayerRuntimeComponent>(World.FindEntityByName("Cutscene"));
    REQUIRE(Run != nullptr);
    return *Run;
}

[[nodiscard]] bool ShotIsActive(runtime::Runtime& Engine) {
    const world::World& World = Engine.GetWorld();
    const auto* const Shot = World.TryGet<world::CameraComponent>(World.FindEntityByName("ShotCamera"));
    REQUIRE(Shot != nullptr);
    return Shot->IsActive;
}

// Two seconds after the start of the run a one second cutscene starts, and plays to its middle.
void PlayToTheMiddle(runtime::Runtime& Engine) {
    world::World& World = Engine.GetWorld();
    const world::EntityId Shot = World.Spawn("ShotCamera");
    World.AddOrReplace<world::TransformComponent>(Shot);
    auto& Camera = World.AddOrReplace<world::CameraComponent>(Shot);
    Camera.IsActive = false;
    Camera.Order = 10;
    World.AddOrReplace<world::ProjectionComponent>(Shot);
    const world::EntityId Player = World.Spawn("Cutscene");
    World.AddOrReplace<world::TransformComponent>(Player);
    auto& Sequence = World.AddOrReplace<world::SequencePlayerComponent>(Player);
    Sequence.Sequence = core::SequencePath("game://sequences/shot.sequence.json");
    Sequence.Bindings.emplace("Shot"_id, World.MakeRef(Shot));

    REQUIRE(Engine.StepFrames(120) == 120ULL);
    World.SendRequest(world::SequencePlayRequest{.Target = World.MakeRef(Player), .TimeSec = 0.0f});
    REQUIRE(Engine.StepFrames(31) == 31ULL);
    REQUIRE(RunOf(Engine).IsRunning());
    REQUIRE(RunOf(Engine).TimeSec > 0.4f);
    REQUIRE(ShotIsActive(Engine));
}

}  // namespace

TEST_CASE("Clip channel sampler reads the later sample at a cut", "[runtime][anim][sequence]") {
    const asset::AnimationAssetData Clip = MakeStageClip();
    const usize Orbit = anim::FindClipChannel(Clip, asset::AnimationTargetProperty::CameraOrbit).value_or(99u);
    REQUIRE(Orbit == 0u);
    CHECK_FALSE(anim::FindClipChannel(Clip, asset::AnimationTargetProperty::EntityField, "Missing.field"));
    std::array<f32, 8> Values{};
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, 1.0f, Values));
    CHECK(Values[4] == Catch::Approx(0.25f));
    CHECK(Values[7] == Catch::Approx(35.0f));
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, CutTime - 1e-3f, Values));
    CHECK(Values[4] == Catch::Approx(0.5f).margin(1e-3f));
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, CutTime, Values));
    CHECK(Values[4] == 1.5f);
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, 10.0f, Values));
    CHECK(Values[4] == 1.5f);
    CHECK(anim::CountClipCutsCrossed(Clip, 1.9f, 2.0f) == 1u);
    CHECK(anim::CountClipCutsCrossed(Clip, 2.0f, 2.1f) == 0u);
    CHECK_FALSE(anim::SampleClipChannel(Clip, 99u, 1.0f, Values));
}

TEST_CASE("Sequence time, camera and sun follow the audio clock", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S;

    REQUIRE(S.Engine.StepFrames(61) == 61ULL);
    const world::SequencePlayerRuntimeComponent& Sequence = S.GetRun();
    CHECK(Sequence.ClipsReady);
    CHECK(Sequence.DurationSec == Catch::Approx(4.0f));
    CHECK(Sequence.TimeSec == 1.0f);
    const auto* Clock = S.Engine.GetWorld().TryGetResource<world::AudioClock>();
    REQUIRE(Clock != nullptr);
    CHECK(Clock->Frames == 48000u + 800u);

    const core::Vec3 Expected = ExpectedOrbitPosition(0.25f);
    const core::Vec3 Actual = S.CameraPosition();
    CHECK(Actual.x == Catch::Approx(Expected.x).margin(1e-5f));
    CHECK(Actual.y == Catch::Approx(Expected.y).margin(1e-5f));
    CHECK(Actual.z == Catch::Approx(Expected.z).margin(1e-5f));
    const auto* Transform = S.Engine.GetWorld().TryGet<world::TransformComponent>(S.Camera);
    const core::Vec3 ToTarget = glm::normalize(core::Vec3{0.0f, 1.0f, 0.0f} - Actual);
    CHECK(glm::dot(Transform->GetForward(), ToTarget) == Catch::Approx(1.0f).margin(1e-5f));
    CHECK(Transform->GetUp().y == Catch::Approx(1.0f).margin(1e-5f));
    const auto* Projection = S.Engine.GetWorld().TryGet<world::ProjectionComponent>(S.Camera);
    CHECK(Projection->FovYDeg.Value == Catch::Approx(35.0f));
    CHECK(S.GetKeyedSun().ColorKeyed);
    CHECK(S.GetKeyedSun().Color.x == Catch::Approx(0.75f));
    CHECK(S.GetKeyedSun().Color.z == Catch::Approx(0.25f));
    CHECK(
        S.Engine.GetWorld().Get<world::DirectionalLightComponent>(S.Sun).Color ==
        world::DirectionalLightComponent{}.Color
    );
    REQUIRE(S.GetKeyedSun().RotationKeyed);
    CHECK((S.GetKeyedSun().Rotation * core::Axis::Forward).y == Catch::Approx(-1.0f).margin(1e-5f));
    CHECK(S.Engine.GetWorld().Get<world::TransformComponent>(S.Sun).Rotation == core::Quat{1.0f, 0.0f, 0.0f, 0.0f});

    const u32 CutSerialBefore = S.Engine.GetWorld().Get<world::CameraComponent>(S.Camera).CutSerial;
    REQUIRE(S.Engine.StepFrames(59) == 59ULL);
    CHECK(S.GetRun().CutCount == 0u);
    CHECK(S.Engine.GetWorld().Get<world::CameraComponent>(S.Camera).CutSerial == CutSerialBefore);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(S.GetRun().TimeSec == 2.0f);
    CHECK(S.GetRun().CutCount == 1u);
    CHECK(S.Engine.GetWorld().Get<world::CameraComponent>(S.Camera).CutSerial == CutSerialBefore + 1u);
    const core::Vec3 AfterCut = S.CameraPosition();
    const core::Vec3 ExpectedAfterCut = ExpectedOrbitPosition(1.5f);
    CHECK(AfterCut.x == Catch::Approx(ExpectedAfterCut.x).margin(1e-5f));
    CHECK(AfterCut.z == Catch::Approx(ExpectedAfterCut.z).margin(1e-5f));
    REQUIRE(S.Engine.StepFrames(10) == 10ULL);
    CHECK(S.GetRun().CutCount == 1u);

    S.Play(std::nullopt, true);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK_FALSE(S.GetRun().Playing);
    const f32 Held = S.GetRun().TimeSec;
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    CHECK(S.GetRun().TimeSec == Held);
    S.Play(std::nullopt);
    REQUIRE(S.Engine.StepFrames(6) == 6ULL);
    CHECK(S.GetRun().TimeSec == Catch::Approx(Held + 0.1f).margin(1e-5f));
}

TEST_CASE("A sequence runs 4 minutes on the audio clock without drift", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    asset::AnimationAssetData LongClip = MakeStageClip();
    LongClip.DurationSec = 240.0f;
    Stage S(StageSequence(), true, {}, std::move(LongClip));

    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    for (u32 Second = 10; Second <= 240u; Second += 10u) {
        REQUIRE(S.Engine.StepFrames(600) == 600ULL);
        INFO("second " << Second);
        REQUIRE(S.GetRun().TimeSec == Catch::Approx(static_cast<f32>(Second)).margin(1e-4));
    }
    CHECK(S.GetRun().TimeSec == 240.0f);
    CHECK(S.GetRun().SeekCount == 0u);
    const auto* Clock = S.Engine.GetWorld().TryGetResource<world::AudioClock>();
    REQUIRE(Clock != nullptr);
    CHECK(Clock->Frames == (240ULL * 48000ULL) + 800u);
}

TEST_CASE(
    "A replay of a playing sequence matches, however long the audio clock has run",
    "[runtime][sequence][replay][audio]"
) {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory GameRoot("plana_sequence_replay");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::filesystem::create_directories(GameRoot.Path / "sequences");
    std::ofstream(GameRoot.Path / "sequences/shot.sequence.json")
        << R"({"SchemaVersion": 1, "Tracks": [{"Name": "Shot", "Type": "Camera", "Keys": [)"
           R"({"TimeSec": 0, "Position": [0, 0, 0]}, {"TimeSec": 10, "Position": [10, 0, 0]}]}]})";
    std::ofstream(GameRoot.Path / "scenes/shot.scene.json")
        << R"({"SchemaVersion": 5, "SceneName": "shot", "Entities": [{"Name": "Cutscene", "Components": {)"
           R"("Transform": {}, "SequencePlayer": {"Sequence": "game://sequences/shot.sequence.json",)"
           R"( "PlayOnStart": true}}}]})";
    runtime::RuntimeConfig Config = MakeRestartConfig(GameRoot.Path);
    Config.InitialScenePath = "game://scenes/shot.scene.json";
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    REQUIRE(Engine.StepFrames(91) == 91ULL);
    CHECK(RunOf(Engine).TimeSec == 1.5f);
    const core::Result<core::Json> Recording = Engine.BuildReplay();
    REQUIRE(Recording);
    REQUIRE(Engine.StartReplay(*Recording));
    REQUIRE(Engine.StepFrames(91) == 91ULL);
    CHECK(RunOf(Engine).TimeSec == 1.5f);
    CHECK(Engine.InspectReplay()["Result"]["Matches"] == true);
}

TEST_CASE("Sequence seek that pauses also pauses the music", "[runtime][sequence][audio]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"Type": "Audio", "Sound": "game://audio/test_tone.wav"})"));
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    REQUIRE(S.GetRun().AudioReady);
    const auto MusicState = [&S]() {
        const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["Streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0];
    };
    CHECK(MusicState()["Playing"] == true);

    S.Play(0.0f, true);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(MusicState()["Playing"] == false);
    const core::Json HeldCursor = MusicState()["CursorFrames"];
    REQUIRE(HeldCursor.IsNumber());
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    CHECK(MusicState()["Playing"] == false);
    CHECK(MusicState()["CursorFrames"] == HeldCursor);
    CHECK(S.GetRun().TimeSec == 0.0f);

    S.Play(0.0f);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(MusicState()["Playing"] == true);
}

TEST_CASE("A paused game holds the music with its sequence and plays on in time", "[runtime][sequence][audio]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"Type": "Audio", "Sound": "game://audio/test_tone.wav"})"));
    world::World& World = S.Engine.GetWorld();
    REQUIRE(gameplay::SetGameStates(World, {"Playing"_id}, "Playing"_id));
    REQUIRE(gameplay::SetPauseStates(World, {"Menu"_id}));
    const auto Music = [&S]() {
        const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["Streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0];
    };
    World.SendRequest(gameplay::GameStateChangeRequest{.Next = "Playing"_id});
    REQUIRE(S.Engine.StepFrames(10) == 10ULL);
    World.SendRequest(gameplay::GamePauseRequest{.Next = "Menu"_id});
    REQUIRE(S.Engine.StepFrames(2) == 2ULL);
    REQUIRE(S.Engine.IsGamePaused());
    CHECK(Music()["Playing"] == false);
    const f32 HeldSec = S.GetRun().TimeSec;
    const core::Json HeldCursor = Music()["CursorFrames"];
    REQUIRE(S.Engine.StepFrames(10) == 10ULL);
    CHECK(S.GetRun().TimeSec == HeldSec);
    CHECK(Music()["CursorFrames"] == HeldCursor);

    World.SendRequest(gameplay::ResumeGame());
    REQUIRE(S.Engine.StepFrames(4) == 4ULL);
    CHECK(Music()["Playing"] == true);
    CHECK(S.GetRun().TimeSec > HeldSec);
    const f32 CursorSec = test::ValueOf(Music()["CursorFrames"].AsF32()) / static_cast<f32>(core::AudioSampleRateHz);
    CHECK(CursorSec == Catch::Approx(S.GetRun().TimeSec).margin(1.0e-3f));
}

#if defined(PLANA_HAS_COOKER)
TEST_CASE("Sequence music given as a manifest key plays the cooked stream", "[runtime][sequence][audio][cooker]") {
    const test::ScopedTemporaryDirectory TemporaryContent("plana_sequence_music");
    std::filesystem::create_directories(TemporaryContent.Path / "cooked");
    const core::Result<cooker::AudioCookSummary> Cooked = cooker::CookAudioFile(
        (test::GetTestGameContentDirectory() / "audio" / "test_tone.wav").string(),
        (TemporaryContent.Path / "cooked").string()
    );
    if (!Cooked) {
        FAIL(Cooked.error().Message);
    }
    REQUIRE(Cooked->LogicalKey == "engine://music/test_tone.wav");

    const test::ScopedConsoleSilence Quiet;
    Stage S(
        StageSequence(std::format(R"(, {{"Type": "Audio", "Sound": "{}"}})", Cooked->LogicalKey)),
        true,
        TemporaryContent.Path.generic_string()
    );
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    CHECK(S.GetRun().AudioReady);
    const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["Streams"];
    REQUIRE(Streams.Size() == 1u);
    CHECK(Streams[0]["Source"] == "paudio");
    CHECK(Streams[0]["Playing"] == true);
}
#endif

TEST_CASE("Sequence music with a negative offset starts that much later", "[runtime][sequence][audio]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"Type": "Audio", "Sound": "game://audio/test_tone.wav", "OffsetSec": -0.5})"));
    const auto Cursor = [&S]() {
        const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["Streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0]["CursorFrames"].AsU64().value_or(std::numeric_limits<u64>::max());
    };

    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    REQUIRE(S.GetRun().AudioReady);
    CHECK(S.GetRun().DurationSec == Catch::Approx(40.5f));
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    CHECK(S.GetRun().TimeSec == 0.5f);
    CHECK(Cursor() == 0u);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(Cursor() == 800u);

    S.Play(0.25f);
    REQUIRE(S.Engine.StepFrames(16) == 16ULL);
    CHECK(Cursor() == 0u);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(Cursor() == 800u);
}

TEST_CASE("Agents play, pause and seek a sequence with the shared edit tools", "[runtime][agent][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(
        StageSequence(R"(, {"Name": "Performer", "Type": "Animation", "Clip": "engine://test_sequence/stage_clip"})"),
        false
    );
    agent::EditorCommandRegistry Commands(S.Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    i32 NextId = 1;
    const auto Call = [&Dispatcher, &NextId](const char* Method, const core::Json& Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", NextId++},
            {"method", Method},
            {"params", Params},
        });
    };
    const std::string PlayerUuid =
        S.Engine.GetWorld().GetUuid(S.Engine.GetWorld().FindEntityByName("Sequence")).ToString();
    const auto SendPlay = [&Call, &PlayerUuid](std::optional<f64> TimeSec, bool Paused) {
        core::Json Fields{{"Target", PlayerUuid}, {"Paused", Paused}};
        if (TimeSec.has_value()) {
            Fields["TimeSec"] = *TimeSec;
        }
        return Call("world_send_request", {{"Type", "SequencePlayRequest"}, {"Fields", std::move(Fields)}});
    };
    const auto InspectSequences = [&Call] {
        const core::Json Query = Call("world_query", core::Json::MakeObject());
        REQUIRE(Query.Contains("result"));
        core::Json Sequences = core::Json::MakeArray();
        for (const core::Json& Entity : Query["result"]["Entities"].Elements()) {
            const core::Json& Player = Entity["Components"]["SequencePlayer"];
            if (!Player.IsObject()) {
                continue;
            }
            const core::Json& Run = Entity["Components"]["SequencePlayerRuntime"];
            const core::Json& Bindings = Player["Bindings"];
            Sequences.PushBack({
                {"Uuid", Entity["Uuid"]},
                {"Playing", Run["Playing"]},
                {"TimeSec", Run["TimeSec"]},
                {"ClipsReady", Run["ClipsReady"]},
                {"Camera", Bindings["Camera"]["Name"]},
                {"SunResolved", Bindings["Sun"].Contains("Name")},
                {"PerformerBound", Bindings.Contains("Performer")},
            });
        }
        REQUIRE(Sequences.Size() == 1u);
        const core::Json Audio = Call("engine_state", {{"Subsystem", "audio"}});
        REQUIRE(Audio.Contains("result"));
        return core::Json{{"Sequences", std::move(Sequences)}, {"AudioClock", Audio["result"]["Clock"]}};
    };

    const core::Json First = InspectSequences()["Sequences"][usize{0}];
    CHECK(First["Uuid"] == PlayerUuid);
    CHECK(First["TimeSec"] == 0.0);
    CHECK(First["Camera"] == "TimelineCamera");
    CHECK(First["SunResolved"] == true);
    CHECK(First["PerformerBound"] == false);

    REQUIRE(Call("entity_patch", {{"Uuid", PlayerUuid}, {"Components", {{"SequencePlayer", {{"PlayOnStart", true}}}}}})
                .Contains("result"));
    REQUIRE(S.Engine.StepFrames(61) == 61ULL);
    const core::Json Inspect = InspectSequences();
    CHECK(Inspect["Sequences"][usize{0}]["Playing"] == true);
    CHECK(Inspect["Sequences"][usize{0}]["TimeSec"].AsF32() == 1.0f);
    CHECK(Inspect["Sequences"][usize{0}]["ClipsReady"] == true);
    CHECK(Inspect["AudioClock"]["SampleRate"] == 48000u);
    CHECK(test::ValueOf(Inspect["AudioClock"]["Frames"].AsU64()) > 0u);

    REQUIRE(SendPlay(3.0, true).Contains("result"));
    REQUIRE(S.Engine.StepFrames(5) == 5ULL);
    CHECK(S.GetRun().TimeSec == 3.0f);
    CHECK(S.GetRun().SeekCount == 1u);
    CHECK(InspectSequences()["Sequences"][usize{0}]["Playing"] == false);

    REQUIRE(SendPlay(std::nullopt, false).Contains("result"));
    REQUIRE(S.Engine.StepFrames(6) == 6ULL);
    CHECK(S.GetRun().TimeSec == Catch::Approx(3.1f).margin(1e-5f));
}

TEST_CASE("A sequence file written after it was first asked for plays", "[runtime][sequence][hotreload]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Root("plana_sequence_late_file");
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-sequence-late-file");
    Config.GameContentRootDirectory = Root.Path.generic_string();
    Config.EnableHotReload = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    const world::EntityId Player = World.Spawn("Cutscene");
    World.AddOrReplace<world::TransformComponent>(Player);
    auto& Sequence = World.AddOrReplace<world::SequencePlayerComponent>(Player);
    Sequence.Sequence = core::SequencePath("game://sequences/late.sequence.json");
    Sequence.PlayOnStart = true;
    REQUIRE(Engine.StepFrames(3) == 3u);

    std::filesystem::create_directories(Root.Path / "sequences");
    std::ofstream(Root.Path / "sequences" / "late.sequence.json") << R"({"SchemaVersion": 1, "Tracks": [
        {"Name": "Camera", "Type": "Camera", "Keys": [
            {"TimeSec": 0, "Position": [0, 1, 0]}, {"TimeSec": 5, "Position": [0, 2, 0]}]}]})";
    REQUIRE(Engine.StepFrames(30) == 30u);
    const auto* Run = World.TryGet<world::SequencePlayerRuntimeComponent>(Player);
    REQUIRE(Run != nullptr);
    CHECK(Run->Started);
}
