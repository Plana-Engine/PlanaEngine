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

constexpr const char* SceneText = R"({"SchemaVersion": 5, "SceneName": "cutscene", "Entities": [
    {"Name": "ShotCamera", "Components": {
        "Transform": {"Position": [9.0, 9.0, 9.0]},
        "Camera": {"IsActive": false, "Order": 1}, "Projection": {"FovYDeg": 45.0}}},
    {"Name": "Ball", "Components": {
        "Transform": {"Position": [0.0, 5.0, 0.0]}, "RigidBody": {}, "Collider": {}}},
    {"Name": "Cutscene", "Components": {
        "Transform": {"Position": [0.0, 0.0, 2.0]},
        "SequencePlayer": {
            "Sequence": "game://sequences/cutscene.sequence.json", "Bindings": {"Camera": "ShotCamera"}}}}]})";

// Two shots of one second, a sound, and an actor only the game spawns.
constexpr const char* SequenceText = R"({"SchemaVersion": 1, "Tracks": [
    {"Name": "Camera", "Type": "Camera", "Keys": [
        {"TimeSec": 0.0, "Position": [0, 1, 0], "FovYDeg": 30},
        {"TimeSec": 1.0, "Position": [2, 1, 0], "FovYDeg": 30},
        {"TimeSec": 1.0, "Position": [0, 3, 0], "FovYDeg": 60},
        {"TimeSec": 2.0, "Position": [0, 5, 0], "FovYDeg": 60}]},
    {"Name": "Actor", "Type": "Animation", "Clip": "engine://models/ual_mannequin/ual_mannequin.glb/anim_none",
     "PreviewPrefab": "game://prefabs/actor.prefab.json"}]})";

constexpr const char* ActorText = R"({"SchemaVersion": 5, "SceneName": "actor", "Entities": [
    {"Name": "Actor", "Components": {"Transform": {}}}]})";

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
constexpr const char* CameraOnlyText = R"({"SchemaVersion": 1, "Tracks": [
    {"Name": "Camera", "Type": "Camera", "Keys": [
        {"TimeSec": 0.0, "Position": [0, 1, 0]}, {"TimeSec": 1.0, "Position": [2, 1, 0]}]},
    {"Type": "Audio", "Sound": "game://audio/test_tone.wav", "OffsetSec": 39.5}]})";

}  // namespace

TEST_CASE("Saving during a sequence preview writes only the edits", "[runtime][sequence]") {
    CutsceneEditor Test;
    Test.Show(1.5);
    REQUIRE(Test.Engine.SaveScene(ScenePath));
    REQUIRE(Test.Engine.LoadScene(ScenePath));
    CHECK(Test.PositionOf("ShotCamera") == core::Vec3{9.0f, 9.0f, 9.0f});
    CHECK_FALSE(Test.Find("Actor").IsValid());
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
