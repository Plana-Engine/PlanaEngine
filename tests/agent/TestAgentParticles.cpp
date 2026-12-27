#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/agent/UndoStack.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Approx;

constexpr std::string_view SparksPath = "game://particles/sparks.particle.json";

[[nodiscard]] core::Json MakeSparks() {
    return {
        {"schema_version", 1},
        {"emitters",
         core::Json::MakeArray({
             {{"name", "sparks"},
              {"max_particles", 64},
              {"spawn", {{"rate_per_sec", 60.0}}},
              {"init",
               core::Json::MakeArray({
                   {{"type", "Lifetime"}, {"sec", 0.5}},
                   {{"type", "ConeVelocity"}, {"half_angle_deg", 20.0}, {"speed_mps", 2.0}},
                   {{"type", "Size"}, {"m", 0.2}},
               })},
              {"render", {{"type", "Sprite"}, {"blend_mode", "Additive"}, {"emissive_nits", 500.0}}}},
             {{"name", "smoke"},
              {"spawn", {{"rate_per_sec", 10.0}}},
              {"init", core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 1.0}}, {{"type", "Size"}, {"m", 0.3}}})},
              {"render", {{"type", "Sprite"}}}},
         })},
    };
}

struct SparksGame {
    test::ScopedConsoleSilence Silence;
    test::ScopedTemporaryDirectory GameRoot{"plana_particle_document"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::AgentDispatcher Dispatcher{Commands, "test"};

    [[nodiscard]] bool Start(runtime::RuntimeConfig Config) {
        std::filesystem::create_directories(GameRoot.Path / "particles");
        WriteSparks(MakeSparks());
        Config.GameContentRootDirectory = GameRoot.Path.string();
        Config.CaptureDirectory = (GameRoot.Path / "captures").string();
        return Engine.Initialize(Config).has_value();
    }

    void WriteSparks(const core::Json& Root) const {
        std::ofstream(GameRoot.Path / "particles" / "sparks.particle.json") << core::ToCanonicalJsonText(Root);
    }

    [[nodiscard]] core::Json ReadSparks() const {
        std::ifstream Stream(GameRoot.Path / "particles" / "sparks.particle.json");
        const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
        return test::ValueOf(core::Json::Parse(Text));
    }

    core::Json Run(std::string_view Method, const core::Json& Params = core::Json::MakeObject()) {
        core::Result<core::Json> Done = Dispatcher.InvokeMethod(Method, Params);
        INFO(Method << ": " << (Done ? std::string() : Done.error().Message));
        REQUIRE(Done);
        return *std::move(Done);
    }

    [[nodiscard]] std::string Refusal(std::string_view Method, const core::Json& Params = core::Json::MakeObject()) {
        const core::Result<core::Json> Done = Dispatcher.InvokeMethod(Method, Params);
        INFO(Method << " " << core::ToCompactJsonText(Params));
        REQUIRE_FALSE(Done);
        return Done.error().Message;
    }

    core::Json Patch(const core::Json& Emitters) {
        return Run("particle_patch", {{"patch", {{"emitters", Emitters}}}});
    }

    [[nodiscard]] const particles::ParticleEffectInstance& Playing() const {
        const auto* const Instances = Engine.GetWorld().TryGetResource<particles::ParticleInstances>();
        REQUIRE(Instances != nullptr);
        REQUIRE(Instances->EntityInstances.size() == 1u);
        return Instances->EntityInstances.begin()->second;
    }
};

}  // namespace

TEST_CASE("scene_load opens a particle effect by itself and plays it toward up", "[agent][particles]") {
    SparksGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-particle-document")));
    Game.Run("scene_load", {{"path", SparksPath}});
    CHECK(Game.Engine.FindOpenParticleEffect() == SparksPath);

    const world::World& World = Game.Engine.GetWorld();
    const world::EntityId Effect = World.Find<world::ParticleEffectComponent>();
    REQUIRE(Effect.IsValid());
    CHECK(World.IsSpawnedAtRuntime(Effect));
    CHECK(World.Get<world::ParticleEffectComponent>(Effect).Playback == core::ParticlePlayback::Continuous);
    CHECK(World.Get<world::GlobalTransformComponent>(Effect).GetForward().y == Approx(1.0f));
    CHECK(World.IsSpawnedAtRuntime(world::ChooseActiveCamera(World).Entity));

    CHECK(Game.Engine.StepFrames(5) == 5u);
    CHECK(Game.Playing().GetSpawnedTotal() > 0u);

    CHECK(Game.Refusal("entity_spawn", {{"name", "Extra"}}).contains("particle_patch"));

    SECTION("what is thrown up starts on the floor, and what falls hangs above it") {
        const core::Json Gravity{{"type", "Acceleration"}, {"mps2", {0.0, -9.81, 0.0}}};
        const auto HeightWithCone = [&](f64 ConeDeg) {
            core::Json Falling = MakeSparks();
            Falling["emitters"][0]["init"][1]["half_angle_deg"] = ConeDeg;
            Falling["emitters"][0]["update"] = core::Json::MakeArray({Gravity});
            Game.WriteSparks(Falling);
            Game.Run("scene_load", {{"path", SparksPath}});
            return World.Get<world::TransformComponent>(World.Find<world::ParticleEffectComponent>()).Position.Y;
        };
        CHECK(HeightWithCone(20.0) == Approx(0.0));
        CHECK(HeightWithCone(180.0) > 1.0);
    }
    SECTION("a broken effect is refused and the open one stays") {
        core::Json Broken = MakeSparks();
        Broken["emitters"][0]["spawn"]["rate_per_sec"] = -1.0;
        Game.WriteSparks(Broken);
        CHECK(Game.Refusal("scene_load", {{"path", SparksPath}}).contains("rate_per_sec"));
        CHECK(Game.Engine.FindOpenParticleEffect() == SparksPath);
    }
    SECTION("stopping play keeps the unsaved changes and plays from the start") {
        Game.Patch({{"sparks", {{"spawn", {{"rate_per_sec", 30.0}}}}}});
        Game.Run("sim_stop");
        CHECK(test::ValueOf(Game.Run("particle_inspect")["unsaved"].AsBool()) == true);
        CHECK(World.Find<world::ParticleEffectComponent>().IsValid());
    }
}

TEST_CASE("particle_patch changes a playing effect live, and undo, reset and save work on it", "[agent][particles]") {
    SparksGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-particle-patch")));
    Game.Run("scene_load", {{"path", SparksPath}});
    Game.Engine.StepFrames(5);
    const u64 SparksKey = Game.Playing().States[0].RenderKey;

    Game.Patch({{"sparks", {{"spawn", {{"rate_per_sec", 120.0}}}, {"init", {{"Size", {{"m", 0.4}}}}}}}});
    CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(120.0f));
    CHECK(Game.Playing().Emitters[0].Size.M.Max == Approx(0.4f));
    CHECK(Game.Playing().Emitters[0].ConeVelocity.SpeedMps.Max == Approx(2.0f));
    Game.Engine.StepFrames(1);
    CHECK(Game.Playing().States[0].RenderKey == SparksKey);
    CHECK(Game.ReadSparks() == MakeSparks());

    SECTION("undo puts the values back and redo brings them again") {
        Game.Run("edit_undo");
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(60.0f));
        CHECK(test::ValueOf(Game.Run("particle_inspect")["unsaved"].AsBool()) == false);
        Game.Run("edit_redo");
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(120.0f));
    }
    SECTION("taking back an older edit keeps the newer ones") {
        Game.Patch({{"sparks", {{"max_particles", 32}, {"init", {{"Rotation", core::Json::MakeObject()}}}}}});
        Game.Patch({{"embers", core::Json::MakeObject()}});
        Game.Run("edit_revert", {{"step", 0}});
        Game.Engine.StepFrames(1);
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(60.0f));
        CHECK(Game.Playing().Emitters[0].Size.M.Max == Approx(0.2f));
        CHECK(Game.Playing().Emitters[0].MaxParticles == 32u);
        const core::Json Kept = Game.Run("particle_inspect")["effect"];
        CHECK(Kept["emitters"]["sparks"]["init"].Contains("Rotation"));
        CHECK(Kept["emitter_order"] == core::Json::MakeArray({"sparks", "smoke", "embers"}));
        Game.Run("edit_undo");
        Game.Engine.StepFrames(1);
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(120.0f));
        CHECK(Game.Playing().Emitters[0].MaxParticles == 32u);
    }
    SECTION("a Fast Restart keeps the unsaved values") {
        const test::ScopedTemporaryDirectory Directory("plana_particle_fast_restart");
        const std::string Snapshot = (Directory.Path / "fast_restart.json").string();
        REQUIRE(Game.Engine.WriteFastRestart(Snapshot));
        Game.Run("particle_reset");
        const core::Result<std::vector<std::string>> Dropped = Game.Engine.LoadFastRestart(Snapshot);
        REQUIRE(Dropped);
        CHECK(Dropped->empty());
        CHECK(Game.Engine.FindOpenParticleEffect() == SparksPath);
        Game.Engine.StepFrames(1);
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(120.0f));
        CHECK(test::ValueOf(Game.Run("particle_inspect")["unsaved"].AsBool()) == true);

        REQUIRE(Game.Engine.RebuildWorld());
        Game.Engine.StepFrames(1);
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(120.0f));
    }
    SECTION("reset plays the file again") {
        Game.Run("particle_reset");
        Game.Engine.StepFrames(1);
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(60.0f));
        Game.Run("edit_undo");
        CHECK(
            test::ValueOf(
                Game.Run("particle_inspect")["effect"]["emitters"]["sparks"]["spawn"]["rate_per_sec"].AsF64()
            ) == 120.0
        );
    }
    SECTION("scene_save writes the file and the effect plays on") {
        Game.Run("scene_save");
        CHECK(test::ValueOf(Game.ReadSparks()["emitters"][0]["spawn"]["rate_per_sec"].AsF64()) == 120.0);
        Game.Engine.StepFrames(3);
        CHECK(Game.Playing().States[0].RenderKey == SparksKey);
        CHECK(test::ValueOf(Game.Run("particle_inspect")["unsaved"].AsBool()) == false);
    }
    SECTION("a file changed meanwhile is neither taken nor written over") {
        core::Json Other = MakeSparks();
        Other["emitters"][0]["spawn"]["rate_per_sec"] = 7.0;
        Game.WriteSparks(Other);
        Game.Engine.StepFrames(2);
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(120.0f));
        CHECK(Game.Refusal("particle_save").contains("changed on disk"));
        CHECK(Game.ReadSparks() == Other);
        Game.Run("particle_save", {{"target_path", "game://particles/copy.particle.json"}});
        CHECK(std::filesystem::exists(Game.GameRoot.Path / "particles" / "copy.particle.json"));
        Game.Run("particle_reset");
        Game.Engine.StepFrames(1);
        CHECK(Game.Playing().Emitters[0].Spawn.RatePerSec == Approx(7.0f));
    }
    SECTION("a wrong value is refused and changes nothing") {
        CHECK(Game.Refusal("particle_patch", {{"patch", {{"emitters", {{"sparks", {{"max_particles", 0}}}}}}}})
                  .contains("max_particles"));
        CHECK(Game.Refusal("particle_patch", {{"patch", {{"emitters", {{"fog", nullptr}}}}}}).contains("fog"));
        CHECK(Game.Playing().Emitters[0].MaxParticles == 64u);
    }
}

TEST_CASE("particle_patch adds, changes and removes emitters and modules by name", "[agent][particles]") {
    SparksGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-particle-emitters")));
    Game.Run("scene_load", {{"path", SparksPath}});

    Game.Patch({
        {"smoke", nullptr},
        {"embers", core::Json::MakeObject()},
        {"sparks",
         {{"init", {{"Size", nullptr}}},
          {"update", {{"Drag", core::Json::MakeObject()}, {"Dissolve", core::Json::MakeObject()}}}}},
    });
    const core::Json Effect = Game.Run("particle_inspect")["effect"];
    CHECK(Effect["emitter_order"] == core::Json::MakeArray({"sparks", "embers"}));
    const core::Json& Sparks = Effect["emitters"]["sparks"];
    CHECK_FALSE(Sparks["init"].Contains("Size"));
    CHECK(test::ValueOf(Sparks["update"]["Drag"]["per_sec"].AsF64()) == 1.0);
    CHECK(Effect["emitters"]["embers"]["init"].Contains("Lifetime"));

    SECTION("switching the renderer drops what the new one cannot have") {
        Game.Patch({{"sparks", {{"render", {{"type", "Ribbon"}}}}}});
        const core::Json Ribbon = Game.Run("particle_inspect")["effect"]["emitters"]["sparks"];
        CHECK(test::ValueOf(Ribbon["render"]["emissive_nits"].AsF64()) == 500.0);
        CHECK(Ribbon["update"].Contains("Drag"));
        CHECK_FALSE(Ribbon["update"].Contains("Dissolve"));
    }
    SECTION("every module and option can be added with its starting values") {
        const core::Json Schema = Game.Run("particle_inspect", {{"include_schema", true}})["schema"];
        for (const std::string_view List : {"init", "update"}) {
            for (const auto& [Type, Section] : Schema[List].Members()) {
                INFO(List << " " << Type);
                Game.Patch({{"embers", {{List, {{Type, core::Json::MakeObject()}}}}}});
            }
        }
        for (const auto& [Option, Section] : Schema["render_options"].Members()) {
            INFO(Option);
            Game.Patch({{"embers", {{"render", {{Option, core::Json::MakeObject()}}}}}});
        }
        CHECK(Game.Run("particle_inspect")["effect"]["emitters"]["embers"]["update"].Size() == Schema["update"].Size());
    }
}

TEST_CASE("particle_patch renames and copies an emitter, and a new one glows like its effect", "[agent][particles]") {
    SparksGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-particle-copies")));
    Game.Run("scene_load", {{"path", SparksPath}});
    Game.Patch(
        {{"sparks_2", {{"copy_of", "sparks"}}}, {"smoke", {{"name", "fumes"}}}, {"dust", core::Json::MakeObject()}}
    );

    const core::Json Effect = Game.Run("particle_inspect")["effect"];
    CHECK(Effect["emitter_order"] == core::Json::MakeArray({"sparks", "fumes", "dust", "sparks_2"}));
    CHECK(Effect["emitters"]["sparks_2"] == Effect["emitters"]["sparks"]);
    CHECK(test::ValueOf(Effect["emitters"]["dust"]["render"]["emissive_nits"].AsF64()) > 0.0);
    CHECK(Game.Refusal("particle_patch", {{"patch", {{"emitters", {{"x", {{"copy_of", "fog"}}}}}}}}).contains("fog"));
    CHECK(
        Game.Refusal("particle_patch", {{"patch", {{"emitters", {{"dust", {{"name", "fumes"}}}}}}}}).contains("name")
    );

    Game.Run("edit_undo");
    CHECK(Game.Run("particle_inspect")["effect"]["emitter_order"] == core::Json::MakeArray({"sparks", "smoke"}));
}

TEST_CASE("particle_create writes an effect that opens and plays", "[agent][particles]") {
    SparksGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-particle-create")));
    constexpr std::string_view NewPath = "game://particles/fresh.particle.json";
    Game.Run("particle_create", {{"path", NewPath}});
    CHECK(Game.Refusal("particle_create", {{"path", NewPath}}).contains("already exists"));
    CHECK(Game.Refusal("particle_create", {{"path", "game://particles/fresh.json"}}).contains(".particle.json"));
    Game.Run("scene_load", {{"path", NewPath}});
    CHECK(Game.Engine.StepFrames(5) == 5u);
    CHECK(Game.Playing().GetSpawnedTotal() > 0u);
}

TEST_CASE("particle_play shows chosen emitters alone without touching the effect", "[agent][particles]") {
    SparksGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-particle-play")));
    Game.Run("scene_load", {{"path", SparksPath}});
    Game.Run("particle_play", {{"only_emitters", {"smoke"}}});
    Game.Engine.StepFrames(2);
    REQUIRE(Game.Playing().Emitters.size() == 1u);
    CHECK(Game.Playing().Emitters[0].Name == "smoke");
    const core::Json Seen = Game.Run("particle_inspect");
    CHECK(Seen["hidden_emitters"] == core::Json::MakeArray({"sparks"}));
    CHECK(test::ValueOf(Seen["unsaved"].AsBool()) == false);
    CHECK(Seen["effect"]["emitters"].Size() == 2u);
    CHECK(Game.Refusal("particle_play", {{"only_emitters", {"fog"}}}).contains("fog"));

    Game.Run("particle_play");
    Game.Engine.StepFrames(2);
    CHECK(Game.Playing().Emitters.size() == 2u);
}

TEST_CASE("render_record shows an effect over time on one sheet", "[agent][particles][render]") {
    SparksGame Game;
    if (!Game.Start(test::MakeGpuSceneConfig("plana-particle-record", SparksPath, 320, 180))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 adapter available; skipping recording test");
    }
    const core::Json Memory = Game.Run("perf_inspect")["memory"];
    CHECK(test::ValueOf(Memory["gpu_used_mb"].AsF64()) > 1.0);
    CHECK(test::ValueOf(Memory["gpu_reserved_mb"].AsF64()) >= test::ValueOf(Memory["gpu_used_mb"].AsF64()));
    Game.Engine.SetSimulationPaused(true);

    const core::Json Recorded = Game.Run(
        "render_record",
        {{"path", "capture/sparks.png"}, {"duration_sec", 1.0}, {"frames_per_sec", 20}, {"still_count", 4}}
    );
    CHECK(test::ValueOf(Recorded["frames"].AsU64()) == 20u);
    REQUIRE(Recorded["stills"].Size() == 4u);
    CHECK(test::ValueOf(Recorded["stills"][3]["at_sec"].AsF64()) == Approx(0.95));
    CHECK(Game.Engine.IsSimulationPaused());

    const core::Result<render::ImageRgba8> Sheet = render::LoadPng(Game.GameRoot.Path / "captures" / "sparks.png");
    REQUIRE(Sheet);
    test::SaveTestImage("render_record", *Sheet);
    CHECK(Sheet->Width == 640u);
    CHECK(Sheet->Height == 360u);
    CHECK(test::ValueOf(Recorded["sound"]["silent_sec"].AsF64()) == Approx(1.0));

    SECTION("the game's sound is in the answer and in the video") {
        // Half a second of a loud tone on the left only, then nothing.
        audio::AudioEngine& Audio = Game.Engine.GetAudioEngine();
        const u32 SampleRate = Audio.GetSampleRate();
        std::vector<f32> Tone(static_cast<usize>(SampleRate / 2u) * 2u, 0.0f);
        for (usize Frame = 0; Frame * 2u < Tone.size(); ++Frame) {
            Tone[Frame * 2u] =
                0.5f * std::sin(static_cast<f32>(Frame) * 1000.0f * 6.2831853f / static_cast<f32>(SampleRate));
        }
        const core::Result<audio::AudioStreamHandle> Opened =
            Audio.OpenStreamFromPcm(std::move(Tone), 2u, audio::SoundCategory::Effects, "tone");
        REQUIRE(Opened);
        Audio.Play(*Opened);
        const bool Video = !platform::FindExecutableOnPath("ffmpeg").empty();
        const core::Json Heard = Game.Run(
            "render_record",
            {{"path", Video ? "capture/tone.mp4" : "capture/tone.png"}, {"duration_sec", 1.0}, {"still_count", 2}}
        );
        const core::Json& Sound = Heard["sound"];
        CHECK(test::ValueOf(Sound["peak_db"].AsF64()) == Approx(-6.0).margin(0.5));
        CHECK(test::ValueOf(Sound["balance"].AsF64()) == Approx(-1.0).margin(0.02));
        CHECK(test::ValueOf(Sound["silent_sec"].AsF64()) == Approx(0.5).margin(0.26));
        CHECK(test::ValueOf(Sound["middle_share"].AsF64()) > 0.5);
        CHECK(Sound["levels"].Size() == 4u);
        if (Video) {
            const std::filesystem::path Captures = Game.GameRoot.Path / "captures";
            const std::vector<u8> File = test::ValueOf(platform::ReadFileBytes(Captures / "tone.mp4"));
            const std::string Bytes(File.begin(), File.end());
            CHECK(Bytes.contains("mp4a"));
            CHECK(Bytes.contains("avc1"));
            CHECK_FALSE(std::filesystem::exists(Captures / "tone.mp4.sound.wav"));
            CHECK_FALSE(std::filesystem::exists(Captures / "tone.mp4.picture.mp4"));
        }
    }

    SECTION("a video too when ffmpeg is there, and a clear refusal when it is not") {
        const core::Json Params{{"path", "capture/sparks.mp4"}, {"duration_sec", 0.5}, {"still_count", 2}};
        if (platform::FindExecutableOnPath("ffmpeg").empty()) {
            CHECK(Game.Refusal("render_record", Params).contains("ffmpeg"));
        } else {
            Game.Run("render_record", Params);
            CHECK(std::filesystem::file_size(Game.GameRoot.Path / "captures" / "sparks.mp4") > 1000u);
            const core::Json Read = Game.Run("capture_read", {{"path", "capture/sparks.mp4"}, {"at_sec", 0.2}});
            CHECK(test::ValueOf(Read["metadata"]["at_sec"].AsF64()) == Approx(0.2));
            CHECK(Read["metadata"]["drawn_camera"].IsObject());
        }
    }
    SECTION("a recording the Editor starts takes the frames the engine draws anyway") {
        REQUIRE(Game.Commands.StartRecording("capture/queued.png", {.FrameCount = 6, .StillCount = 2}));
        CHECK(Game.Refusal("render_record", {{"path", "capture/other.png"}}).contains("still running"));
        CHECK_FALSE(std::filesystem::exists(Game.GameRoot.Path / "captures" / "queued.png"));
        Game.Engine.StepFrames(6);
        CHECK(std::filesystem::exists(Game.GameRoot.Path / "captures" / "queued.png"));
    }
    SECTION("a recording finished early ends with the next frame and leaves out the stills it did not reach") {
        REQUIRE(Game.Commands.StartRecording(
            "capture/open_end.png",
            {.FrameCount = 160, .StillCount = 16, .PlaysSimulation = false}
        ));
        CHECK(Game.Engine.IsSimulationPaused());
        Game.Engine.StepFrames(12);
        agent::SceneRecorder& Recorder = Game.Commands.GetRecorder();
        Recorder.Finish();
        CHECK_FALSE(Recorder.Poll());
        Game.Engine.StepFrames(1);
        REQUIRE(Recorder.Poll());
        const core::Json Ended = test::ValueOf(Recorder.GetResult());
        CHECK(test::ValueOf(Ended["frames"].AsU64()) == 13u);
        CHECK(Ended["stills"].Size() == 2u);
        const core::Result<render::ImageRgba8> Stills =
            render::LoadPng(Game.GameRoot.Path / "captures" / "open_end.png");
        REQUIRE(Stills);
        CHECK(Stills->Height == 180u);
    }
}
