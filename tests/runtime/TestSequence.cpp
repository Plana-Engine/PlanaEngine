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
        "DirectionalLight.color",
        {0.0f, 4.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f}
    );
    const core::Quat Down = core::RotationFacing(-core::Axis::Up);
    AddChannel(
        Clip,
        asset::AnimationTargetProperty::EntityField,
        "Transform.rotation",
        {0.0f, 4.0f},
        {Down.w, Down.x, Down.y, Down.z, Down.w, Down.x, Down.y, Down.z}
    );
    Clip.CutTimes = {CutTime};
    return Clip;
}

// The stage sequence's tracks: the clip's camera and sun, plus Extra (more track objects, comma-led).
[[nodiscard]] std::string StageSequence(std::string_view Extra = {}) {
    return std::string(R"({"schema_version": 1, "tracks": [)") +
        R"({"name": "Camera", "type": "Camera", "clip": "engine://test_sequence/stage_clip"},)" +
        R"({"name": "Sun", "type": "Light", "clip": "engine://test_sequence/stage_clip"})" + std::string(Extra) + "]}";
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
    return runtime::SequenceFormat::Parse(Root.value_or(core::Json{}), "test.sequence.json");
}

void CheckRefused(std::string_view Tracks, std::string_view Reason) {
    const core::Result<runtime::SequenceDescription> Parsed =
        ParseSequence(std::string(R"({"schema_version": 1, "tracks": [)") + std::string(Tracks) + "]}");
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

TEST_CASE("Sequence files read every track type and refuse what cannot play", "[runtime][sequence]") {
    const core::Result<runtime::SequenceDescription> Parsed = ParseSequence(R"({
        "schema_version": 1, "lock_player_input": true, "tracks": [
        {"name": "Camera", "type": "Camera", "keys": [
            {"time_sec": 0.0, "position": [0, 1, 4], "rotation": [0, 90, 0], "fov_y_deg": 40},
            {"time_sec": 1.0, "position": [0, 1, 2]},
            {"time_sec": 1.0, "position": [5, 1, 0]}]},
        {"name": "Monster", "type": "Animation", "clip": "game://animations/roar"},
        {"name": "Sun", "type": "Light", "clip": "engine://motions/sun"},
        {"type": "Audio", "sound": "game://audio/test_tone.wav", "offset_sec": 0.5}]})");
    REQUIRE(Parsed);
    CHECK(Parsed->LockPlayerInput);
    CHECK_FALSE(Parsed->HoldAtEnd);
    REQUIRE(Parsed->Tracks.size() == 4u);
    CHECK(Parsed->Tracks[0].Type == runtime::SequenceTrackType::Camera);
    REQUIRE(Parsed->Tracks[0].Keys.size() == 3u);
    CHECK(Parsed->Tracks[0].Keys[0].FovYDeg == 40.0f);
    CHECK_FALSE(Parsed->Tracks[0].Keys[1].FovYDeg.has_value());
    CHECK((Parsed->Tracks[0].Keys[0].Rotation * core::Axis::Forward).x == Catch::Approx(-1.0f).margin(1e-5f));
    CHECK(Parsed->Tracks[1].Name == "Monster"_id);
    CHECK(Parsed->Tracks[1].Clip.GetPath() == "game://animations/roar");
    CHECK(Parsed->Tracks[3].Sound.GetPath() == "game://audio/test_tone.wav");
    CHECK(Parsed->Tracks[3].OffsetSec == 0.5f);
    CHECK_FALSE(Parsed->Tracks[3].SoundCategory.has_value());

    CheckRefused(R"({"name": "C", "type": "Camera"})", "either clip or keys");
    CheckRefused(
        R"({"name": "C", "type": "Camera", "clip": "engine://a", "keys": [{"time_sec": 0, "position": [0, 0, 0]}]})",
        "either clip or keys"
    );
    CheckRefused(R"({"type": "Animation", "clip": "engine://a"})", "name: names the entity");
    CheckRefused(R"({"name": "A", "type": "Animation"})", "has a clip and no keys");
    CheckRefused(R"({"type": "Audio"})", "has a sound");
    CheckRefused(
        R"({"name": "L", "type": "Light", "clip": "engine://a", "preview_prefab": "game://prefabs/b.prefab.json"})",
        "only an Animation track has a preview_prefab"
    );
    CheckRefused(R"({"name": "A", "type": "Animation", "clip": "engine://a", "sound": "engine://b"})", "only an Audio");
    CheckRefused(
        R"({"name": "A", "type": "Animation", "clip": "engine://a", "sound_category": "Ui"})",
        "only an Audio"
    );
    CheckRefused(
        R"({"name": "A", "type": "Animation", "clip": "engine://a"}, {"name": "A", "type": "Light", "clip": "engine://a"})",
        "names another track too"
    );
    CheckRefused(
        R"({"name": "A", "type": "Camera", "clip": "engine://a"}, {"name": "B", "type": "Camera", "clip": "engine://a"})",
        "one Camera track"
    );
    CheckRefused(
        R"({"name": "C", "type": "Camera", "keys": [{"time_sec": 1, "position": [0, 0, 0]}, {"time_sec": 0, "position": [0, 0, 0]}]})",
        "keys go in time order"
    );
    CheckRefused(
        R"({"name": "C", "type": "Camera", "keys": [{"time_sec": 1, "position": [0, 0, 0]}, {"time_sec": 1, "position": [0, 0, 0]}, {"time_sec": 1, "position": [0, 0, 0]}]})",
        "at most two keys"
    );
    CheckRefused(
        R"({"name": "C", "type": "Camera", "keys": [{"time_sec": 0, "position": [0, 0, 0], "fov_y_deg": 0}]})",
        "fov_y_deg"
    );
    CheckRefused(R"({"name": "C", "type": "Spline", "clip": "engine://a"})", "Spline");
    CHECK_FALSE(ParseSequence(R"({"schema_version": 2, "tracks": []})"));
    CHECK_FALSE(ParseSequence(R"({"schema_version": 1})"));
}

TEST_CASE("Sequence keys blend between keys and jump at a cut", "[runtime][sequence]") {
    const std::vector<runtime::SequenceKey> Keys{
        {.TimeSec = 1.0f, .Position = {0.0f, 0.0f, 0.0f}, .FovYDeg = 40.0f},
        {.TimeSec = 3.0f,
         .Position = {2.0f, 0.0f, 0.0f},
         .Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 90.0f, 0.0f}),
         .FovYDeg = 60.0f},
        {.TimeSec = 3.0f, .Position = {10.0f, 0.0f, 0.0f}},
    };
    CHECK(runtime::SampleSequenceKeys(Keys, 0.0f).Position.x == 0.0f);
    const runtime::SampledKey Middle = runtime::SampleSequenceKeys(Keys, 2.0f);
    CHECK(Middle.Position.x == Catch::Approx(1.0f));
    CHECK(test::ValueOf(Middle.FovYDeg) == Catch::Approx(50.0f));
    CHECK(core::PitchYawRollDegOf(Middle.Rotation).y == Catch::Approx(45.0f).margin(1e-3f));
    CHECK(runtime::SampleSequenceKeys(Keys, 3.0f).Position.x == 10.0f);
    CHECK(runtime::SampleSequenceKeys(Keys, 9.0f).Position.x == 10.0f);
    CHECK(runtime::CountSequenceKeyCutsCrossed(Keys, 2.9f, 3.0f) == 1u);
    CHECK(runtime::CountSequenceKeyCutsCrossed(Keys, 3.0f, 3.1f) == 0u);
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
        << R"({"schema_version": 1, "tracks": [{"name": "Shot", "type": "Camera", "keys": [)"
           R"({"time_sec": 0, "position": [0, 0, 0]}, {"time_sec": 10, "position": [10, 0, 0]}]}]})";
    std::ofstream(GameRoot.Path / "scenes/shot.scene.json")
        << R"({"schema_version": 5, "scene_name": "shot", "entities": [{"name": "Cutscene", "components": {)"
           R"("Transform": {}, "SequencePlayer": {"sequence": "game://sequences/shot.sequence.json",)"
           R"( "play_on_start": true}}}]})";
    runtime::RuntimeConfig Config = MakeRestartConfig(GameRoot.Path);
    Config.InitialScenePath = "game://scenes/shot.scene.json";
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    REQUIRE(Engine.StepFrames(91) == 91ULL);
    CHECK(RunOf(Engine).TimeSec == 1.5f);
    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);
    REQUIRE(Engine.StartReplay(*Recording, -1.0));
    REQUIRE(Engine.StepFrames(91) == 91ULL);
    CHECK(RunOf(Engine).TimeSec == 1.5f);
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);
}

TEST_CASE("Sequence seek lands on the same state from anywhere", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    struct Result {
        f32 Time = 0.0f;
        core::Vec3 CameraPosition{0.0f};
        core::Quat CameraRotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Vec3 SunColor{0.0f};
        u32 Seeks = 0;
        u32 CutSerialDelta = 0;
    };
    const auto Run = [](u32 TicksBeforeSeek) {
        Stage S;
        REQUIRE(S.Engine.StepFrames(TicksBeforeSeek) == TicksBeforeSeek);
        const u32 SerialBefore = S.Engine.GetWorld().Get<world::CameraComponent>(S.Camera).CutSerial;
        S.Play(1.5f);
        REQUIRE(S.Engine.StepFrames(1) == 1ULL);
        CHECK(S.GetRun().TimeSec == 1.5f);
        REQUIRE(S.Engine.StepFrames(12) == 12ULL);
        Result Out{};
        Out.Time = S.GetRun().TimeSec;
        Out.CameraPosition = S.CameraPosition();
        Out.CameraRotation = S.Engine.GetWorld().Get<world::TransformComponent>(S.Camera).Rotation;
        Out.SunColor = S.GetKeyedSun().Color;
        Out.Seeks = S.GetRun().SeekCount;
        Out.CutSerialDelta = S.Engine.GetWorld().Get<world::CameraComponent>(S.Camera).CutSerial - SerialBefore;
        return Out;
    };
    const Result FromLater = Run(181u);
    const Result FromStart = Run(2u);
    CHECK(FromLater.Time == Catch::Approx(1.7f).margin(1e-5f));
    CHECK(FromLater.Time == FromStart.Time);
    CHECK(FromLater.CameraPosition == FromStart.CameraPosition);
    CHECK(FromLater.CameraRotation == FromStart.CameraRotation);
    CHECK(FromLater.SunColor == FromStart.SunColor);
    CHECK(FromLater.Seeks == 1u);
    CHECK(FromLater.CutSerialDelta == 1u);
    CHECK(FromStart.CutSerialDelta == 1u);
}

TEST_CASE("Sequence seek that pauses also pauses the music", "[runtime][sequence][audio]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"type": "Audio", "sound": "game://audio/test_tone.wav"})"));
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    REQUIRE(S.GetRun().AudioReady);
    const auto MusicState = [&S]() {
        const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0];
    };
    CHECK(MusicState()["playing"] == true);

    S.Play(0.0f, true);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(MusicState()["playing"] == false);
    const core::Json HeldCursor = MusicState()["cursor_frames"];
    REQUIRE(HeldCursor.IsNumber());
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    CHECK(MusicState()["playing"] == false);
    CHECK(MusicState()["cursor_frames"] == HeldCursor);
    CHECK(S.GetRun().TimeSec == 0.0f);

    S.Play(0.0f);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(MusicState()["playing"] == true);
}

TEST_CASE("A paused game holds the music with its sequence and plays on in time", "[runtime][sequence][audio]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"type": "Audio", "sound": "game://audio/test_tone.wav"})"));
    world::World& World = S.Engine.GetWorld();
    REQUIRE(gameplay::SetGameStates(World, {"Playing"_id}, "Playing"_id));
    REQUIRE(gameplay::SetPauseStates(World, {"Menu"_id}));
    const auto Music = [&S]() {
        const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0];
    };
    World.SendRequest(gameplay::GameStateChangeRequest{.Next = "Playing"_id});
    REQUIRE(S.Engine.StepFrames(10) == 10ULL);
    World.SendRequest(gameplay::GamePauseRequest{.Next = "Menu"_id});
    REQUIRE(S.Engine.StepFrames(2) == 2ULL);
    REQUIRE(S.Engine.IsGamePaused());
    CHECK(Music()["playing"] == false);
    const f32 HeldSec = S.GetRun().TimeSec;
    const core::Json HeldCursor = Music()["cursor_frames"];
    REQUIRE(S.Engine.StepFrames(10) == 10ULL);
    CHECK(S.GetRun().TimeSec == HeldSec);
    CHECK(Music()["cursor_frames"] == HeldCursor);

    World.SendRequest(gameplay::ResumeGame());
    REQUIRE(S.Engine.StepFrames(4) == 4ULL);
    CHECK(Music()["playing"] == true);
    CHECK(S.GetRun().TimeSec > HeldSec);
    const f32 CursorSec = test::ValueOf(Music()["cursor_frames"].AsF32()) / static_cast<f32>(core::AudioSampleRateHz);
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
        StageSequence(std::format(R"(, {{"type": "Audio", "sound": "{}"}})", Cooked->LogicalKey)),
        true,
        TemporaryContent.Path.generic_string()
    );
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    CHECK(S.GetRun().AudioReady);
    const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["streams"];
    REQUIRE(Streams.Size() == 1u);
    CHECK(Streams[0]["source"] == "paudio");
    CHECK(Streams[0]["playing"] == true);
}
#endif

TEST_CASE("Sequence stops by itself at its end and says so once", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S;

    REQUIRE(S.Engine.StepFrames(241) == 241ULL);
    CHECK(S.GetRun().TimeSec == 4.0f);
    CHECK_FALSE(S.GetRun().AtEnd);
    CHECK(S.FinishedMessages() == 0u);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(S.GetRun().AtEnd);
    CHECK_FALSE(S.GetRun().Playing);
    CHECK(S.GetRun().TimeSec == 4.0f);
    REQUIRE(S.FinishedMessages() == 1u);
    const world::SequenceFinishedMessage Finished =
        S.Engine.GetWorld().ReadMessages<world::SequenceFinishedMessage>()[0];
    CHECK(S.Engine.GetWorld().Resolve(Finished.Player) == S.Player);
    CHECK(Finished.Sequence.GetPath() == StagePath);
    REQUIRE(S.Engine.StepFrames(30) == 30ULL);
    CHECK(S.GetRun().TimeSec == 4.0f);
    CHECK(S.FinishedMessages() == 0u);

    S.Play(1.0f);
    REQUIRE(S.Engine.StepFrames(31) == 31ULL);
    CHECK_FALSE(S.GetRun().AtEnd);
    CHECK(S.GetRun().TimeSec == Catch::Approx(1.5f).margin(1e-5f));
}

TEST_CASE("A sequence whose clip cannot load still ends and gives the input back", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(
        R"({"schema_version": 1, "lock_player_input": true, "tracks": [
            {"name": "Camera", "type": "Camera", "keys": [
                {"time_sec": 0.0, "position": [0, 2, 6]},
                {"time_sec": 0.5, "position": [0, 2, 4]}]},
            {"name": "Actor", "type": "Animation", "clip": "engine://test_sequence/missing_clip"}]})",
        false
    );
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    S.Play(0.0f);

    usize Finished = 0;
    for (u32 Tick = 0; Tick < 120u; ++Tick) {
        REQUIRE(S.Engine.StepFrames(1) == 1ULL);
        Finished += S.FinishedMessages();
    }
    CHECK(S.GetRun().Started);
    CHECK(S.GetRun().AtEnd);
    CHECK(S.GetRun().TimeSec == Catch::Approx(0.5f));
    CHECK(Finished == 1u);

    platform::ResolvedInputActions Input{};
    Input.MoveVector = core::Vec2{1.0f, 0.0f};
    REQUIRE(S.Engine.SubmitPlayerInput(1u, Input));
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    const auto* Inputs = std::as_const(S.Engine.GetWorld()).TryGetResource<gameplay::PlayerInputs>();
    REQUIRE(Inputs != nullptr);
    CHECK(Inputs->Slots[1].MoveVector.x == 1.0f);
}

TEST_CASE("Sequence music with a negative offset starts that much later", "[runtime][sequence][audio]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"type": "Audio", "sound": "game://audio/test_tone.wav", "offset_sec": -0.5})"));
    const auto Cursor = [&S]() {
        const core::Json Streams = S.Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0]["cursor_frames"].AsU64().value_or(std::numeric_limits<u64>::max());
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

TEST_CASE("Sequence drives its performer without overwriting the authored settings", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"name": "Dancer", "type": "Animation", "clip": "engine://test_sequence/stage_clip"})"));
    world::World& World = S.Engine.GetWorld();
    const world::EntityId Dancer = World.Spawn("Dancer");
    World.AddOrReplace<world::TransformComponent>(Dancer);
    World.AddOrReplace<world::MeshComponent>(Dancer);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Dancer);
    World.AddOrReplace<anim::AnimatorComponent>(Dancer).StartTimeSec = 0.25f;
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Dancer).Graph =
        core::AnimationGraphPath(test::BlendSpaceGraph);
    World.AddOrReplace<anim::ExpressionComponent>(Dancer).AutoBlinkEnabled = true;
    S.GetPlayer().Bindings.emplace("Dancer"_id, World.MakeRef(Dancer));

    REQUIRE(S.Engine.StepFrames(61) == 61ULL);
    const auto* Animator = World.TryGet<anim::AnimatorComponent>(Dancer);
    const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Dancer);
    REQUIRE(Animator != nullptr);
    REQUIRE(Run != nullptr);
    CHECK(Run->ExternalDriveApplied);
    CHECK(Run->ExternalClipPath.GetPath() == ClipPath);
    CHECK(Run->ExternalTimeSec == S.GetRun().TimeSec);
    CHECK(World.TakeRequests<anim::AnimationExternalDriveRequest>().empty());
    CHECK(Animator->Playing);
    CHECK(Animator->StartTimeSec == 0.25f);
    CHECK_FALSE(World.Has<anim::AnimationClipPlayerComponent>(Dancer));
    REQUIRE(World.TryGet<anim::AnimationGraphPlayerComponent>(Dancer) != nullptr);
    CHECK(World.Get<anim::AnimationGraphPlayerComponent>(Dancer).Graph.GetPath() == test::BlendSpaceGraph);
    CHECK(World.Get<anim::ExpressionComponent>(Dancer).AutoBlinkEnabled);

    World.Remove<world::SequencePlayerComponent>(S.Player);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK_FALSE(World.Get<anim::AnimatorRuntimeComponent>(Dancer).ExternalDriveApplied);
    CHECK(World.Has<anim::AnimationGraphPlayerComponent>(Dancer));
}

TEST_CASE("Sequence pose holds through zero-dt refreshes between ticks", "[runtime][sequence][anim]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(StageSequence(R"(, {"name": "Dancer", "type": "Animation", "clip": "engine://test_sequence/dance"})"));
    asset::AssetManager& Assets = S.Engine.GetAssetManager();

    asset::SkeletonAssetData Skeleton{};
    Skeleton.RootJointIndex = 0u;
    Skeleton.Joints.push_back(asset::SkeletonJointDescription{.Name = "Root", .ParentIndex = -1});
    Skeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "Hips",
            .ParentIndex = 0,
            .BindTranslation = core::Vec3{0.0f, 1.0f, 0.0f}
        }
    );
    Assets.RegisterMemorySkeleton("engine://test_sequence/skeleton", Skeleton);
    asset::AnimationAssetData Dance{};
    Dance.LogicalPath = "engine://test_sequence/dance";
    Dance.ClipName = "dance";
    Dance.DurationSec = 4.0f;
    Dance.KeyframeTimes = {0.0f, 4.0f};
    Dance.KeyframeValues = {0.0f, 1.0f, 0.0f, 4.0f, 1.0f, 0.0f};
    asset::AnimationChannelBinaryDescription Slide{};
    Slide.TargetJointIndex = 1u;
    Slide.TargetProperty = asset::AnimationTargetProperty::Translation;
    Slide.Interpolation = asset::AnimationInterpolation::Linear;
    Slide.SampleCount = 2u;
    Dance.Channels.push_back(Slide);
    Assets.RegisterMemoryAnimation("engine://test_sequence/dance", Dance);

    world::World& World = S.Engine.GetWorld();
    const world::EntityId Dancer = World.Spawn("Dancer");
    World.AddOrReplace<world::TransformComponent>(Dancer);
    World.AddOrReplace<world::MeshComponent>(Dancer);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Dancer).SkeletonAssetPath =
        core::SkeletonPath("engine://test_sequence/skeleton");
    World.AddOrReplace<anim::AnimatorComponent>(Dancer);
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Dancer);
    S.GetPlayer().Bindings.emplace("Dancer"_id, World.MakeRef(Dancer));

    REQUIRE(S.Engine.StepFrames(61) == 61ULL);
    const auto HipsX = [&S, Dancer]() {
        const auto Matrices = plana::anim::FindModelSpaceMatrices(S.Engine.GetWorld(), Dancer);
        REQUIRE(Matrices.size() == 2u);
        return Matrices[1][3].x;
    };
    const f32 TickX = HipsX();
    CHECK(TickX == Catch::Approx(S.GetRun().TimeSec).margin(0.02f));
    CHECK(TickX > 0.5f);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Dancer).ExternalDriveApplied);

    test::RunAnimationTick(S.Engine.GetAnimationEngine(), World, Assets, S.Engine.GetJobSystem(), 0.0f);
    CHECK(HipsX() == Catch::Approx(TickX).margin(1e-4f));

    // A seek while the simulation is paused holds as well.
    S.Engine.SetSimulationPaused(true);
    S.Play(3.0f, true);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(HipsX() == Catch::Approx(3.0f).margin(1e-4f));
    test::RunAnimationTick(S.Engine.GetAnimationEngine(), World, Assets, S.Engine.GetJobSystem(), 0.0f);
    CHECK(HipsX() == Catch::Approx(3.0f).margin(1e-4f));
    S.Engine.SetSimulationPaused(false);

    World.Remove<world::SequencePlayerComponent>(S.Player);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK_FALSE(World.Get<anim::AnimatorRuntimeComponent>(Dancer).ExternalDriveApplied);
    CHECK(HipsX() == Catch::Approx(0.0f).margin(1e-4f));
    test::RunAnimationTick(S.Engine.GetAnimationEngine(), World, Assets, S.Engine.GetJobSystem(), 0.0f);
    CHECK(HipsX() == Catch::Approx(0.0f).margin(1e-4f));
}

TEST_CASE("A camera track's shot is placed from the player entity, wherever it stands", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(
        R"({"schema_version": 1, "tracks": [
            {"name": "Camera", "type": "Camera", "keys": [
                {"time_sec": 0.0, "position": [1, 2, 6], "rotation": [-10, 0, 0]},
                {"time_sec": 5.0, "position": [1, 2, 6], "rotation": [-10, 0, 0]}]}]})",
        false
    );
    world::World& World = S.Engine.GetWorld();
    auto Anchor = World.Get<world::TransformComponent>(S.Player);
    Anchor.Position = core::WorldPosition64{30000.25, 5.0, -20000.5};
    Anchor.Rotation = core::QuatFromPitchYawRollDeg(core::Vec3{0.0f, 90.0f, 0.0f});
    World.Set(S.Player, Anchor);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);

    S.Play(0.0f);
    REQUIRE(S.Engine.StepFrames(2) == 2ULL);
    const auto& Shot = World.Get<world::TransformComponent>(S.Camera);
    // Turned 90 degrees left (yaw), the shot's +z (behind) points along +x and its +x (right) along -z.
    CHECK(Shot.Position.X == Catch::Approx(30006.25).margin(1e-5));
    CHECK(Shot.Position.Y == Catch::Approx(7.0).margin(1e-5));
    CHECK(Shot.Position.Z == Catch::Approx(-20001.5).margin(1e-5));
    const core::Quat Expected = core::QuatFromPitchYawRollDeg(core::Vec3{-10.0f, 90.0f, 0.0f});
    CHECK(std::abs(glm::dot(Shot.Rotation, Expected)) == Catch::Approx(1.0f).margin(1e-5f));
}

TEST_CASE(
    "A cutscene takes the view and the players' input, and gives both back at its end",
    "[runtime][sequence][gameplay]"
) {
    const test::ScopedConsoleSilence Quiet;
    Stage S(
        R"({"schema_version": 1, "lock_player_input": true, "tracks": [
            {"name": "Shot", "type": "Camera", "keys": [
                {"time_sec": 0.0, "position": [0, 2, 6], "rotation": [-10, 0, 0], "fov_y_deg": 40},
                {"time_sec": 0.5, "position": [0, 2, 4], "rotation": [-10, 0, 0], "fov_y_deg": 50},
                {"time_sec": 0.5, "position": [4, 2, 0], "rotation": [0, 90, 0], "fov_y_deg": 50},
                {"time_sec": 1.0, "position": [4, 2, 0], "rotation": [0, 90, 0]}]}]})",
        false
    );
    world::World& World = S.Engine.GetWorld();
    const world::EntityId Shot = World.Spawn("CutsceneCamera");
    World.AddOrReplace<world::TransformComponent>(Shot);
    auto& ShotCamera = World.AddOrReplace<world::CameraComponent>(Shot);
    ShotCamera.IsActive = false;
    ShotCamera.Order = 10;
    World.AddOrReplace<world::ProjectionComponent>(Shot);
    S.GetPlayer().Bindings = {{"Shot"_id, World.MakeRef(Shot)}};
    const auto MovingInput = [&S] {
        platform::ResolvedInputActions Input{};
        Input.MoveVector = core::Vec2{1.0f, 0.0f};
        REQUIRE(S.Engine.SubmitPlayerInput(1u, Input));
    };
    const auto SlotOneMove = [&World] {
        const auto* Inputs = std::as_const(World).TryGetResource<gameplay::PlayerInputs>();
        REQUIRE(Inputs != nullptr);
        return Inputs->Slots[1].MoveVector.x;
    };

    REQUIRE(S.Engine.StepFrames(29) == 29ULL);
    MovingInput();
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(SlotOneMove() == 1.0f);
    CHECK_FALSE(S.GetRun().Started);
    CHECK(world::ActiveCameraOf(World) == S.Camera);
    CHECK(World.Get<world::TransformComponent>(Shot).Position.X == 0.0);

    S.Play(0.0f);
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(S.GetRun().IsRunning());
    CHECK(World.Get<world::CameraComponent>(Shot).IsActive);
    CHECK(world::UpdateActiveCamera(World) == Shot);
    MovingInput();
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(SlotOneMove() == 0.0f);

    REQUIRE(S.Engine.StepFrames(14) == 14ULL);
    const auto& Placed = World.Get<world::TransformComponent>(Shot);
    CHECK(S.GetRun().TimeSec == Catch::Approx(0.25f).margin(1e-5f));
    CHECK(Placed.Position.Z == Catch::Approx(5.0).margin(1e-4));
    CHECK(World.Get<world::ProjectionComponent>(Shot).FovYDeg.Value == Catch::Approx(45.0f).margin(1e-3f));
    const u32 CutsBefore = S.GetRun().CutCount;
    REQUIRE(S.Engine.StepFrames(15) == 15ULL);
    CHECK(S.GetRun().CutCount == CutsBefore + 1u);
    CHECK(Placed.Position.X == Catch::Approx(4.0).margin(1e-4));
    CHECK(World.Get<world::ProjectionComponent>(Shot).FovYDeg.Value == Catch::Approx(50.0f).margin(1e-3f));

    usize Finished = 0;
    for (u32 Tick = 0; Tick < 60u && !S.GetRun().AtEnd; ++Tick) {
        REQUIRE(S.Engine.StepFrames(1) == 1ULL);
        Finished += S.FinishedMessages();
    }
    CHECK(S.GetRun().AtEnd);
    CHECK(Finished == 1u);
    CHECK_FALSE(World.Get<world::CameraComponent>(Shot).IsActive);
    CHECK(world::UpdateActiveCamera(World) == S.Camera);
    MovingInput();
    REQUIRE(S.Engine.StepFrames(1) == 1ULL);
    CHECK(SlotOneMove() == 1.0f);
}

TEST_CASE("Agents play, pause and seek a sequence with the shared edit tools", "[runtime][agent][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    Stage S(
        StageSequence(R"(, {"name": "Performer", "type": "Animation", "clip": "engine://test_sequence/stage_clip"})"),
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
        core::Json Fields{{"target", PlayerUuid}, {"paused", Paused}};
        if (TimeSec.has_value()) {
            Fields["time_sec"] = *TimeSec;
        }
        return Call("world_send_request", {{"type", "SequencePlayRequest"}, {"fields", std::move(Fields)}});
    };
    const auto InspectSequences = [&Call] {
        const core::Json Query = Call("world_query", core::Json::MakeObject());
        REQUIRE(Query.Contains("result"));
        core::Json Sequences = core::Json::MakeArray();
        for (const core::Json& Entity : Query["result"]["entities"].Elements()) {
            const core::Json& Player = Entity["components"]["SequencePlayer"];
            if (!Player.IsObject()) {
                continue;
            }
            const core::Json& Run = Entity["components"]["SequencePlayerRuntime"];
            const core::Json& Bindings = Player["bindings"];
            Sequences.PushBack({
                {"uuid", Entity["uuid"]},
                {"playing", Run["playing"]},
                {"time_sec", Run["time_sec"]},
                {"clips_ready", Run["clips_ready"]},
                {"camera", Bindings["Camera"]["name"]},
                {"sun_resolved", Bindings["Sun"].Contains("name")},
                {"performer_bound", Bindings.Contains("Performer")},
            });
        }
        REQUIRE(Sequences.Size() == 1u);
        const core::Json Audio = Call("engine_state", {{"subsystem", "audio"}});
        REQUIRE(Audio.Contains("result"));
        return core::Json{{"sequences", std::move(Sequences)}, {"audio_clock", Audio["result"]["clock"]}};
    };

    const core::Json First = InspectSequences()["sequences"][usize{0}];
    CHECK(First["uuid"] == PlayerUuid);
    CHECK(First["time_sec"] == 0.0);
    CHECK(First["camera"] == "TimelineCamera");
    CHECK(First["sun_resolved"] == true);
    CHECK(First["performer_bound"] == false);

    REQUIRE(Call(
                "entity_patch",
                {{"uuid", PlayerUuid}, {"components", {{"SequencePlayer", {{"play_on_start", true}}}}}}
    ).Contains("result"));
    REQUIRE(S.Engine.StepFrames(61) == 61ULL);
    const core::Json Inspect = InspectSequences();
    CHECK(Inspect["sequences"][usize{0}]["playing"] == true);
    CHECK(Inspect["sequences"][usize{0}]["time_sec"].AsF32() == 1.0f);
    CHECK(Inspect["sequences"][usize{0}]["clips_ready"] == true);
    CHECK(Inspect["audio_clock"]["sample_rate"] == 48000u);
    CHECK(test::ValueOf(Inspect["audio_clock"]["frames"].AsU64()) > 0u);

    REQUIRE(SendPlay(3.0, true).Contains("result"));
    REQUIRE(S.Engine.StepFrames(5) == 5ULL);
    CHECK(S.GetRun().TimeSec == 3.0f);
    CHECK(S.GetRun().SeekCount == 1u);
    CHECK(InspectSequences()["sequences"][usize{0}]["playing"] == false);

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
    std::ofstream(Root.Path / "sequences" / "late.sequence.json") << R"({"schema_version": 1, "tracks": [
        {"name": "Camera", "type": "Camera", "keys": [
            {"time_sec": 0, "position": [0, 1, 0]}, {"time_sec": 5, "position": [0, 2, 0]}]}]})";
    REQUIRE(Engine.StepFrames(30) == 30u);
    const auto* Run = World.TryGet<world::SequencePlayerRuntimeComponent>(Player);
    REQUIRE(Run != nullptr);
    CHECK(Run->Started);
}

TEST_CASE("A cutscene goes on and gives the view back after a rebuild or a Fast Restart", "[runtime][sequence]") {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory GameRoot("plana_sequence_restart");
    std::filesystem::create_directories(GameRoot.Path / "sequences");
    std::ofstream(GameRoot.Path / "sequences" / "shot.sequence.json")
        << R"({"schema_version": 1, "tracks": [{"name": "Shot", "type": "Camera", "keys": [
            {"time_sec": 0.0, "position": [0, 2, 6]}, {"time_sec": 1.0, "position": [0, 2, 4]}]}]})";

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeRestartConfig(GameRoot.Path)));
    PlayToTheMiddle(Engine);
    const f32 TimeBefore = RunOf(Engine).TimeSec;

    SECTION("the world is rebuilt in the same process (game code reload)") {
        REQUIRE(Engine.RebuildWorld());
        REQUIRE(Engine.StepFrames(5) == 5ULL);
        CHECK(RunOf(Engine).TimeSec > TimeBefore);
        REQUIRE(Engine.StepFrames(60) == 60ULL);
        CHECK(RunOf(Engine).AtEnd);
        CHECK_FALSE(ShotIsActive(Engine));
    }
    SECTION("another process goes on from the Fast Restart file") {
        const std::string Snapshot = (GameRoot.Path / "fast_restart.json").string();
        REQUIRE(Engine.WriteFastRestart(Snapshot));
        runtime::Runtime Restarted;
        REQUIRE(Restarted.Initialize(MakeRestartConfig(GameRoot.Path)));
        REQUIRE(Restarted.LoadFastRestart(Snapshot));
        REQUIRE(Restarted.StepFrames(5) == 5ULL);
        CHECK(RunOf(Restarted).TimeSec > TimeBefore);
        REQUIRE(Restarted.StepFrames(60) == 60ULL);
        CHECK(RunOf(Restarted).AtEnd);
        CHECK_FALSE(ShotIsActive(Restarted));
        Restarted.Shutdown();
    }
    Engine.Shutdown();
}
