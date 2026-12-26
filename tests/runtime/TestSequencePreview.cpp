#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <optional>
#include <string>
#include <string_view>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr const char* ScenePath = "game://scenes/cutscene.scene.json";

constexpr const char* SceneText = R"({"schema_version": 5, "scene_name": "cutscene", "entities": [
    {"name": "ShotCamera", "components": {
        "Transform": {"position": [9.0, 9.0, 9.0]},
        "Camera": {"is_active": false, "order": 1}, "Projection": {"fov_y_deg": 45.0}}},
    {"name": "Ball", "components": {
        "Transform": {"position": [0.0, 5.0, 0.0]}, "RigidBody": {}, "Collider": {}}},
    {"name": "Cutscene", "components": {
        "Transform": {"position": [0.0, 0.0, 2.0]},
        "SequencePlayer": {
            "sequence": "game://sequences/cutscene.sequence.json", "bindings": {"Camera": "ShotCamera"}}}}]})";

// Two shots of one second, a sound, and an actor only the game spawns.
constexpr const char* SequenceText = R"({"schema_version": 1, "tracks": [
    {"name": "Camera", "type": "Camera", "keys": [
        {"time_sec": 0.0, "position": [0, 1, 0], "fov_y_deg": 30},
        {"time_sec": 1.0, "position": [2, 1, 0], "fov_y_deg": 30},
        {"time_sec": 1.0, "position": [0, 3, 0], "fov_y_deg": 60},
        {"time_sec": 2.0, "position": [0, 5, 0], "fov_y_deg": 60}]},
    {"name": "Actor", "type": "Animation", "clip": "engine://models/ual_mannequin/ual_mannequin.glb/anim_none",
     "preview_prefab": "game://prefabs/actor.prefab.json"}]})";

constexpr const char* ActorText = R"({"schema_version": 5, "scene_name": "actor", "entities": [
    {"name": "Actor", "components": {"Transform": {}}}]})";

struct CutsceneEditor {
    test::ScopedConsoleSilence Quiet;
    test::ScopedTemporaryDirectory GameRoot{"plana_sequence_preview_test"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::AgentDispatcher Dispatcher{Commands, "test"};

    CutsceneEditor(const CutsceneEditor&) = delete;
    CutsceneEditor& operator=(const CutsceneEditor&) = delete;
    explicit CutsceneEditor(std::string_view Sequence = SequenceText) {
        Write("scenes/cutscene.scene.json", SceneText);
        Write("sequences/cutscene.sequence.json", Sequence);
        Write("prefabs/actor.prefab.json", ActorText);
        std::filesystem::create_directories(GameRoot.Path / "audio");
        std::filesystem::copy(test::GetTestGameContentDirectory() / "audio" / "test_tone.wav", GameRoot.Path / "audio");
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-sequence-preview-test", ScenePath);
        Config.GameContentRootDirectory = GameRoot.Path.generic_string();
        REQUIRE(Engine.Initialize(Config));
        Engine.SetSimulationPaused(true);
        REQUIRE(Engine.StepFrames(2) == 2u);
    }
    ~CutsceneEditor() {
        Engine.Shutdown();
    }

    void Write(std::string_view Path, std::string_view Text) const {
        const std::filesystem::path File = GameRoot.Path / std::string(Path);
        std::filesystem::create_directories(File.parent_path());
        std::ofstream(File) << Text;
    }

    [[nodiscard]] world::EntityId Find(std::string_view Name) const {
        return Engine.GetWorld().FindEntityByName(Name);
    }
    [[nodiscard]] core::Vec3 PositionOf(std::string_view Name) {
        return Engine.GetWorld()
            .Get<world::TransformComponent>(Find(Name))
            .Position.ToCameraRelative(core::WorldPosition64{});
    }
    [[nodiscard]] bool IsShotCameraActive() {
        return Engine.GetWorld().Get<world::CameraComponent>(Find("ShotCamera")).IsActive;
    }

    void Show(std::optional<f64> TimeSec, bool Playing = false) {
        REQUIRE(Engine.PreviewSequence(Engine.GetWorld().GetUuid(Find("Cutscene")), TimeSec, Playing));
        REQUIRE(Engine.StepFrames(1) == 1u);
    }
    [[nodiscard]] core::Json Run(std::string_view Tool, const core::Json& Params) {
        core::Json Result;
        i32 ErrorCode = 0;
        std::string Error;
        const bool Ok = test::InvokeTool(Dispatcher, Tool, Params, Result, ErrorCode, Error);
        INFO(Tool << " -> " << Error);
        REQUIRE(Ok);
        return Result;
    }
};

// The sequence without the actor, whose clip never loads.
constexpr const char* CameraOnlyText = R"({"schema_version": 1, "tracks": [
    {"name": "Camera", "type": "Camera", "keys": [
        {"time_sec": 0.0, "position": [0, 1, 0]}, {"time_sec": 1.0, "position": [2, 1, 0]}]},
    {"type": "Audio", "sound": "game://audio/test_tone.wav", "offset_sec": 39.5}]})";

}  // namespace

TEST_CASE("A sequence preview shows any moment of a cutscene without starting play", "[runtime][sequence]") {
    CutsceneEditor Test;
    Test.Show(0.5);
    CHECK(Test.PositionOf("ShotCamera").x == Catch::Approx(1.0f));
    CHECK(Test.IsShotCameraActive());
    Test.Show(1.5);
    CHECK(Test.PositionOf("ShotCamera").y == Catch::Approx(4.0f));
    Test.Show(0.5);
    CHECK(Test.PositionOf("ShotCamera").x == Catch::Approx(1.0f));
    CHECK(Test.PositionOf("ShotCamera").y == Catch::Approx(1.0f));
    REQUIRE(Test.Engine.StepFrames(20) == 20u);
    CHECK(test::ValueOf(Test.Engine.TryGetSequencePreview()).TimeSec == Catch::Approx(0.5));
    CHECK_FALSE(Test.Engine.HasPlayStarted());
    CHECK(Test.PositionOf("Ball").y == 5.0f);
}

TEST_CASE("Stop ends a sequence preview: what it moved goes back and unsaved edits stay", "[runtime][sequence]") {
    CutsceneEditor Test;
    Test.Show(1.5);
    CHECK(Test.Find("Actor").IsValid());
    const core::Json Patched = Test.Run(
        "entity_patch",
        {{"uuid", test::UuidOfNamed(Test.Engine.GetWorld(), "Ball")},
         {"components", {{"Transform", {{"position", {1.0, 6.0, 0.0}}}}}}}
    );
    CHECK(Patched.IsObject());
    CHECK(Test.Run("sim_stop", core::Json::MakeObject())["stopped"] == true);
    CHECK_FALSE(Test.Engine.TryGetSequencePreview().has_value());
    CHECK(Test.PositionOf("ShotCamera") == core::Vec3{9.0f, 9.0f, 9.0f});
    CHECK(
        Test.Engine.GetWorld().Get<world::ProjectionComponent>(Test.Find("ShotCamera")).FovYDeg.Value ==
        Catch::Approx(45.0f)
    );
    CHECK_FALSE(Test.IsShotCameraActive());
    CHECK_FALSE(Test.Find("Actor").IsValid());
    CHECK(Test.PositionOf("Ball").y == 6.0f);
    CHECK(Test.Engine.GetSceneEdits().GetEntityCount() == 1u);
    CHECK(Test.Run("sim_stop", core::Json::MakeObject())["stopped"] == false);
}

TEST_CASE("Saving during a sequence preview writes only the edits", "[runtime][sequence]") {
    CutsceneEditor Test;
    Test.Show(1.5);
    REQUIRE(Test.Engine.SaveScene(ScenePath));
    REQUIRE(Test.Engine.LoadScene(ScenePath));
    CHECK(Test.PositionOf("ShotCamera") == core::Vec3{9.0f, 9.0f, 9.0f});
    CHECK_FALSE(Test.Find("Actor").IsValid());
}

TEST_CASE("A playing sequence preview moves only the cutscene, and its last picture stays", "[runtime][sequence]") {
    CutsceneEditor Test(CameraOnlyText);
    REQUIRE(test::ValueOf(Test.Engine.DescribeSequence(Test.Find("Cutscene"))).LengthSec == Catch::Approx(1.0));
    Test.Show(0.0, true);
    REQUIRE(Test.Engine.StepFrames(30) == 30u);
    const auto Playing = [&Test] {
        return test::ValueOf(Test.Engine.TryGetSequencePreview()).Playing;
    };
    CHECK(Playing());
    CHECK(test::ValueOf(Test.Engine.TryGetSequencePreview()).TimeSec == Catch::Approx(0.5).margin(0.02));
    CHECK(Test.PositionOf("ShotCamera").x == Catch::Approx(1.0f).margin(0.05));
    CHECK(Test.Engine.GetAudioEngine().Inspect()["streams"][0]["playing"] == true);
    CHECK(Test.PositionOf("Ball").y == 5.0f);
    CHECK_FALSE(Test.Engine.HasPlayStarted());

    Test.Show(std::nullopt, false);
    const f64 HeldSec = test::ValueOf(Test.Engine.TryGetSequencePreview()).TimeSec;
    REQUIRE(Test.Engine.StepFrames(10) == 10u);
    CHECK(test::ValueOf(Test.Engine.TryGetSequencePreview()).TimeSec == HeldSec);
    CHECK(Test.Engine.GetAudioEngine().Inspect()["streams"][0]["playing"] == false);

    Test.Show(std::nullopt, true);
    REQUIRE(Test.Engine.StepFrames(60) == 60u);
    CHECK_FALSE(Playing());
    CHECK(test::ValueOf(Test.Engine.TryGetSequencePreview()).TimeSec == Catch::Approx(1.0));
    CHECK(Test.PositionOf("ShotCamera").x == Catch::Approx(2.0f));
    CHECK(Test.IsShotCameraActive());
}

TEST_CASE("A cutscene follows edits of its start until play begins", "[runtime][sequence]") {
    CutsceneEditor Test(CameraOnlyText);
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Player = Test.Find("Cutscene");
    const auto PlayOnStart = [&](bool On) {
        World.Get<world::SequencePlayerComponent>(Player).PlayOnStart = On;
        REQUIRE(Test.Engine.StepFrames(1) == 1u);
        return World.Get<world::SequencePlayerRuntimeComponent>(Player).Started;
    };
    CHECK(PlayOnStart(true));
    CHECK_FALSE(PlayOnStart(false));
    Test.Engine.SetSimulationPaused(false);
    REQUIRE(Test.Engine.StepFrames(3) == 3u);
    CHECK_FALSE(World.Get<world::SequencePlayerRuntimeComponent>(Player).Started);
}

TEST_CASE("Another sequence plays from its own start", "[runtime][sequence]") {
    CutsceneEditor Test(CameraOnlyText);
    Test.Write("sequences/other.sequence.json", CameraOnlyText);
    world::World& World = Test.Engine.GetWorld();
    const world::EntityId Player = Test.Find("Cutscene");
    World.Get<world::SequencePlayerComponent>(Player).PlayOnStart = true;
    Test.Engine.SetSimulationPaused(false);
    REQUIRE(Test.Engine.StepFrames(20) == 20u);
    CHECK(World.Get<world::SequencePlayerRuntimeComponent>(Player).TimeSec > 0.2f);
    World.Get<world::SequencePlayerComponent>(Player).Sequence =
        core::SequencePath("game://sequences/other.sequence.json");
    REQUIRE(Test.Engine.StepFrames(1) == 1u);
    CHECK(World.Get<world::SequencePlayerRuntimeComponent>(Player).TimeSec < 0.1f);
    CHECK(World.Get<world::SequencePlayerRuntimeComponent>(Player).Playing);
}

TEST_CASE("Play after a sequence preview starts from the scene, not from the previewed moment", "[runtime][sequence]") {
    CutsceneEditor Test;
    Test.Show(1.5);
    Test.Engine.SetSimulationPaused(false);
    REQUIRE(Test.Engine.StepFrames(5) == 5u);
    CHECK(Test.Engine.HasPlayStarted());
    CHECK_FALSE(Test.Engine.TryGetSequencePreview().has_value());
    CHECK_FALSE(Test.IsShotCameraActive());
    CHECK(Test.PositionOf("ShotCamera") == core::Vec3{9.0f, 9.0f, 9.0f});
    CHECK(Test.PositionOf("Ball").y < 5.0f);
    const core::Uuid Player = Test.Engine.GetWorld().GetUuid(Test.Find("Cutscene"));
    CHECK_FALSE(Test.Engine.PreviewSequence(Player, 0.5, false));
    Test.Engine.SetSimulationPaused(true);
    CHECK_FALSE(Test.Engine.PreviewSequence(Player, 0.5, false));
}

TEST_CASE(
    "sequence_preview answers once the moment is shown and refuses other entities",
    "[runtime][agent][sequence]"
) {
    CutsceneEditor Test(CameraOnlyText);
    const world::World& World = Test.Engine.GetWorld();
    const core::Json Shown =
        Test.Run("sequence_preview", {{"uuid", test::UuidOfNamed(World, "Cutscene")}, {"time_sec", 0.25}});
    CHECK(Shown["time_sec"] == 0.25);
    CHECK(Shown["length_sec"] == 1.0);
    CHECK(Shown["playing"] == false);
    CHECK(Test.PositionOf("ShotCamera").x == Catch::Approx(0.5f));
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    CHECK_FALSE(
        test::InvokeTool(
            Test.Dispatcher,
            "sequence_preview",
            {{"uuid", test::UuidOfNamed(World, "Ball")}, {"time_sec", 0.25}},
            Result,
            ErrorCode,
            Error
        )
    );
}

TEST_CASE("A sequence is described by its shots, clips and sounds", "[runtime][sequence]") {
    CutsceneEditor Test;
    const runtime::SequenceInfo Info = test::ValueOf(Test.Engine.DescribeSequence(Test.Find("Cutscene")));
    CHECK(Info.LengthSec == Catch::Approx(2.0));
    REQUIRE(Info.Tracks.size() == 2u);
    REQUIRE(Info.Tracks[0].Spans.size() == 2u);
    CHECK(Info.Tracks[0].Spans[1].StartSec == Catch::Approx(1.0));
    CHECK(Info.Tracks[0].Spans[1].EndSec == Catch::Approx(2.0));
    CHECK(Info.Tracks[0].Spans[1].Label == "2");
    CHECK_FALSE(Test.Engine.DescribeSequence(Test.Find("Ball")).has_value());
}
