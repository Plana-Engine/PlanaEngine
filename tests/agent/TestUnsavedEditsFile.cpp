// The copy of the unsaved edits a crashed Editor leaves and the next one restores (agent::UnsavedEditsFile).

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UnsavedEditsFile.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/GameState.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* PostUuid = "018f3a10-0000-4000-8000-0000000000e1";
constexpr std::string_view YardPath = "game://scenes/yard.scene.json";
constexpr std::string_view RoomPath = "game://scenes/room.scene.json";

// A game folder with two scenes and the file the Editor keeps its unsaved edits in. It outlives the runs on it.
struct CrashedYard {
    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory Root{"plana_unsaved_edits"};
    std::filesystem::path GameRoot = Root.Path / "game";
    std::filesystem::path KeptFile = Root.Path / "unsaved_edits.json";

    CrashedYard() {
        std::filesystem::create_directories(GameRoot / "scenes");
        WriteScene("yard");
        WriteScene("room");
    }
    void WriteScene(const std::string& Name) const {
        const core::Json Scene{
            {"schema_version", 5},
            {"scene_name", Name},
            {"entities",
             {{{"uuid", PostUuid}, {"name", "Post"}, {"components", {{"Transform", core::Json::MakeObject()}}}}}},
        };
        std::ofstream(GameRoot / "scenes" / (Name + ".scene.json")) << core::ToCanonicalJsonText(Scene);
    }
    [[nodiscard]] core::Json ReadKept() const {
        std::ostringstream Text;
        Text << std::ifstream(KeptFile).rdbuf();
        return test::ValueOf(core::Json::Parse(Text.str()));
    }
};

// One run on the yard. Destroying it without Close is the crash: nothing tidies the kept file.
struct YardRun {
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::UnsavedEditsFile& Kept = Commands.GetUnsavedEditsFile();
    agent::UnsavedEditsFile::TimePoint Now;

    explicit YardRun(const CrashedYard& Yard) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-unsaved-edits");
        Config.GameContentRootDirectory = Yard.GameRoot.string();
        REQUIRE(Engine.Initialize(Config));
        REQUIRE(Engine.LoadScene(YardPath));
        Kept.Open(Yard.KeptFile);
    }
    ~YardRun() {
        Engine.Shutdown();
    }
    YardRun(const YardRun&) = delete;
    YardRun& operator=(const YardRun&) = delete;

    core::Json Run(std::string_view Name, const core::Json& Params) {
        core::Result<core::Json> Done = Commands.Invoke(Name, Params, agent::EditSource::Person());
        INFO(Name << ": " << (Done ? "" : Done.error().Message));
        REQUIRE(Done.has_value());
        return *std::move(Done);
    }
    void MovePost(f64 X) {
        Run("entity_patch", {{"uuid", PostUuid}, {"components", {{"Transform", {{"position", {X, 0.0, 0.0}}}}}}});
    }
    void SetReferenceRate(f64 Hz) {
        Run("tuning_patch", {{"domain", "spring_bone"}, {"patch", {{"reference_rate_hz", Hz}}}});
    }
    void Keep() {
        Now += agent::UnsavedEditsFile::WriteInterval;
        Commands.AutosaveUnsavedEdits(Now);
    }
    [[nodiscard]] f64 GetPostX() const {
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(PostUuid));
        const world::World& World = Engine.GetWorld();
        return World.Get<world::TransformComponent>(World.FindEntityByUuid(Id)).Position.X;
    }
    [[nodiscard]] core::Json GetReferenceRate() const {
        const core::Json Tuning = Engine.GetWorld().TuningToJson("spring_bone", core::FieldFilter::Saved);
        return Tuning["reference_rate_hz"];
    }
};

}  // namespace

TEST_CASE("Unsaved particle effect edits of a crashed run come back, still unsaved", "[agent][unsaved_edits]") {
    constexpr std::string_view FirePath = "game://particles/fire.particle.json";
    const CrashedYard Yard;
    std::filesystem::create_directories(Yard.GameRoot / "particles");
    std::ofstream(Yard.GameRoot / "particles" / "fire.particle.json") << core::ToCanonicalJsonText({
        {"schema_version", 1},
        {"emitters",
         core::Json::MakeArray({
             {{"name", "flames"},
              {"spawn", {{"rate_per_sec", 60.0}}},
              {"init", core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 0.5}}, {{"type", "Size"}, {"m", 0.2}}})},
              {"render", {{"type", "Sprite"}}}},
         })},
    });
    {
        YardRun Crashed(Yard);
        REQUIRE(Crashed.Engine.LoadScene(FirePath));
        Crashed.Run("particle_patch", {{"patch", {{"emitters", {{"flames", {{"spawn", {{"rate_per_sec", 90.0}}}}}}}}}});
        Crashed.Keep();
    }
    YardRun Next(Yard);
    REQUIRE(Next.Kept.TryGetLeftover().has_value());
    Next.Run("scene_recover", core::Json::MakeObject());
    CHECK(Next.Engine.FindOpenParticleEffect() == FirePath);
    const runtime::ParticleEffectState Effect = test::ValueOf(Next.Engine.GetParticleEffectEdits().Read(FirePath));
    CHECK(Effect.Unsaved);
    CHECK(test::ValueOf(Effect.Root["emitters"][0u]["spawn"]["rate_per_sec"].AsF64()) == 90.0);
}

TEST_CASE("Unsaved scene and tuning edits of a crashed run come back, still unsaved", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    core::Json Edits;
    {
        YardRun Crashed(Yard);
        Crashed.MovePost(3.0);
        Crashed.Run("entity_spawn", {{"name", "Fence"}});
        Crashed.SetReferenceRate(77.0);
        Crashed.Keep();
        Edits = Crashed.Engine.GetSceneEdits().ToJson();
    }
    YardRun Next(Yard);
    REQUIRE(Next.Kept.TryGetLeftover().has_value());
    CHECK(test::ValueOf(Next.Kept.TryGetLeftover()).CountEntities() == 2u);

    // Edits of the new run never replace the ones that wait for an answer.
    Next.MovePost(9.0);
    Next.Keep();
    CHECK(Yard.ReadKept()["scene_edits"] == Edits);

    const core::Json Restored = Next.Run("scene_recover", core::Json::MakeObject());
    CHECK(Restored["scene_path"] == YardPath);
    CHECK(Restored["edited_entities"] == 2);
    CHECK(Restored["skipped_edit_entities"].IsEmpty());
    CHECK(Restored["tunings"] == core::Json::MakeArray({"spring_bone"}));
    CHECK(Restored["problems"].IsEmpty());
    CHECK(Next.GetPostX() == 3.0);
    CHECK(Next.GetReferenceRate() == 77.0);
    CHECK(Next.Engine.GetSceneEdits().ToJson() == Edits);

    // A second crash loses nothing either.
    Next.Keep();
    CHECK(Yard.ReadKept()["scene_edits"] == Edits);
    CHECK(Yard.ReadKept()["tunings"].Contains("spring_bone"));
    CHECK_FALSE(
        Next.Commands.Invoke("scene_recover", core::Json::MakeObject(), agent::EditSource::Person()).has_value()
    );
}

TEST_CASE("The kept file goes once nothing is unsaved and with a normal end", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    YardRun Run(Yard);
    Run.MovePost(3.0);
    Run.Keep();
    REQUIRE(std::filesystem::exists(Yard.KeptFile));

    SECTION("saving the scene") {
        Run.Run("scene_save", {{"path", YardPath}});
        Run.Keep();
    }
    SECTION("undoing the edit") {
        Run.Run("edit_undo", core::Json::MakeObject());
        Run.Keep();
    }
    SECTION("closing the Editor") {
        Run.Kept.Close();
    }
    CHECK_FALSE(std::filesystem::exists(Yard.KeptFile));
}

TEST_CASE("A run that failed leaves its unsaved edits for the next one", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    {
        YardRun Failed(Yard);
        Failed.MovePost(3.0);
        Failed.Commands.KeepUnsavedEditsForNextRun();
        Failed.Kept.Close();
    }
    YardRun Next(Yard);
    REQUIRE(Next.Kept.TryGetLeftover().has_value());
    Next.Run("scene_recover", core::Json::MakeObject());
    CHECK(Next.GetPostX() == 3.0);
}

TEST_CASE("Edits are kept at once, then at most once per interval", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    YardRun Run(Yard);
    const auto KeptEdits = [&Yard] {
        return Yard.ReadKept()["scene_edits"];
    };
    Run.Keep();
    CHECK_FALSE(std::filesystem::exists(Yard.KeptFile));
    Run.MovePost(1.0);
    Run.Keep();
    const core::Json First = KeptEdits();
    Run.MovePost(2.0);
    Run.Commands.AutosaveUnsavedEdits(Run.Now + std::chrono::milliseconds(1));
    CHECK(KeptEdits() == First);
    // The edit held back is written later without another one.
    Run.Keep();
    CHECK(KeptEdits() != First);
}

TEST_CASE("Leftover edits can be discarded, and wait when their scene cannot open", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    {
        YardRun Crashed(Yard);
        Crashed.MovePost(3.0);
        Crashed.Keep();
    }
    SECTION("discard") {
        YardRun Next(Yard);
        Next.Run("scene_recover", {{"discard", true}});
        CHECK_FALSE(std::filesystem::exists(Yard.KeptFile));
        CHECK(Next.GetPostX() == 0.0);
    }
    SECTION("nobody answers") {
        {
            YardRun Next(Yard);
            Next.Kept.Close();
        }
        CHECK(YardRun(Yard).Kept.TryGetLeftover().has_value());
    }
    SECTION("the scene file is broken") {
        YardRun Next(Yard);
        std::ofstream(Yard.GameRoot / "scenes" / "yard.scene.json") << "{";
        CHECK_FALSE(
            Next.Commands.Invoke("scene_recover", core::Json::MakeObject(), agent::EditSource::Person()).has_value()
        );
        CHECK(Next.Kept.TryGetLeftover().has_value());
        CHECK(std::filesystem::exists(Yard.KeptFile));
    }
    SECTION("the kept file is broken") {
        std::ofstream(Yard.KeptFile) << "{";
        YardRun Next(Yard);
        CHECK_FALSE(Next.Kept.TryGetLeftover().has_value());
        Next.MovePost(4.0);
        Next.Keep();
        CHECK(Yard.ReadKept()["scene_path"] == YardPath);
    }
}

TEST_CASE("Leftover edits can be put off until the next start", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    {
        YardRun Crashed(Yard);
        Crashed.MovePost(3.0);
        Crashed.Keep();
    }
    {
        YardRun Next(Yard);
        Next.Run("scene_recover", {{"put_off", true}});
        CHECK_FALSE(Next.Kept.TryGetLeftover().has_value());
        CHECK(Next.GetPostX() == 0.0);
        // This run's own edits are kept as ever, and its own crash takes nothing from the ones put off.
        Next.MovePost(4.0);
        Next.Keep();
        CHECK(std::filesystem::exists(Yard.KeptFile));
    }
    YardRun Third(Yard);
    Third.Run("scene_recover", core::Json::MakeObject());
    CHECK(Third.GetPostX() == 4.0);
    CHECK_FALSE(Third.Kept.TryGetLeftover().has_value());
    Third.Run("scene_save", {{"path", YardPath}});
    Third.Kept.Close();

    YardRun Fourth(Yard);
    REQUIRE(Fourth.Kept.TryGetLeftover().has_value());
    Fourth.Run("scene_recover", core::Json::MakeObject());
    CHECK(Fourth.GetPostX() == 3.0);
    Fourth.Kept.Close();
    CHECK_FALSE(YardRun(Yard).Kept.TryGetLeftover().has_value());
}

TEST_CASE("The leftover edits of other Editors are offered one after another", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    const std::filesystem::path Second = Yard.Root.Path / "second.json";
    const std::filesystem::path Third = Yard.Root.Path / "third.json";
    for (const auto& [File, X] : {std::pair{Second, 5.0}, std::pair{Third, 6.0}}) {
        YardRun Crashed(Yard);
        Crashed.Kept.Open(File);
        Crashed.MovePost(X);
        Crashed.Keep();
    }
    const std::filesystem::path Lock = Yard.Root.Path / "second.lock";
    YardRun Run(Yard);
    REQUIRE_FALSE(Run.Kept.TryGetLeftover().has_value());
    std::vector<platform::ExclusiveFileLock> Marks;
    core::Result<platform::ExclusiveFileLock> Mark = platform::ExclusiveFileLock::TryAcquire(Lock);
    REQUIRE(Mark.has_value());
    Marks.push_back(*std::move(Mark));
    Run.Kept.OfferAlso({Second, Third}, std::move(Marks));
    REQUIRE(Run.Kept.TryGetLeftover().has_value());
    CHECK_FALSE(platform::ExclusiveFileLock::TryAcquire(Lock).has_value());

    SECTION("restoring one leaves the next for another start") {
        const core::Json Restored = Run.Run("scene_recover", core::Json::MakeObject());
        CHECK(Restored["others_waiting"] == 1u);
        CHECK(Run.GetPostX() == 5.0);
        CHECK_FALSE(std::filesystem::exists(Second));
        CHECK(std::filesystem::exists(Yard.KeptFile));
        CHECK(std::filesystem::exists(Third));
    }
    SECTION("putting off or discarding one asks about the next") {
        Run.Run("scene_recover", {{"put_off", true}});
        CHECK(test::ValueOf(Run.Kept.TryGetLeftover()).File == Third);
        Run.Run("scene_recover", {{"discard", true}});
        CHECK(std::filesystem::exists(Second));
        CHECK_FALSE(std::filesystem::exists(Third));
    }
    CHECK_FALSE(Run.Kept.TryGetLeftover().has_value());
    CHECK(platform::ExclusiveFileLock::TryAcquire(Lock).has_value());
}

TEST_CASE("Edits of the scene Play began in are kept while the game is in another scene", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    {
        YardRun Crashed(Yard);
        Crashed.Engine.SetSimulationPaused(true);
        Crashed.MovePost(3.0);
        Crashed.Engine.SetSimulationPaused(false);
        REQUIRE(Crashed.Engine.StepFrames(2) == 2u);
        Crashed.Engine.GetWorld().SendRequest(gameplay::SceneLoadRequest{.Path = core::ScenePath(RoomPath)});
        REQUIRE(Crashed.Engine.StepFrames(3) == 3u);
        REQUIRE(Crashed.Engine.GetLoadedScenePath() == RoomPath);
        Crashed.Keep();
    }
    YardRun Next(Yard);
    REQUIRE(Next.Engine.LoadScene(RoomPath));
    Next.Run("scene_recover", core::Json::MakeObject());
    CHECK(Next.Engine.GetLoadedScenePath() == YardPath);
    CHECK(Next.GetPostX() == 3.0);
}

TEST_CASE("Unsaved material looks come back after a crash", "[agent][unsaved_edits][material]") {
    const CrashedYard Yard;
    const std::string Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";
    const std::string Scene = "game://scenes/character_closeup.scene.json";
    std::filesystem::copy(test::GetTestGameContentDirectory(), Yard.GameRoot, std::filesystem::copy_options::recursive);
    {
        YardRun Crashed(Yard);
        REQUIRE(Crashed.Engine.LoadScene(Scene));
        Crashed.Run("material_patch", {{"path", Cloth}, {"fields", {{"role", "Hair"}}}});
        Crashed.Keep();
    }
    YardRun Next(Yard);
    const core::Json Restored = Next.Run("scene_recover", core::Json::MakeObject());
    CHECK(Restored["materials"] == 1);
    CHECK(Restored["problems"].IsEmpty());
    CHECK(runtime::CaptureMaterialOverrides(Next.Engine)[Cloth]["role"] == "Hair");
}

TEST_CASE("The copy of the unsaved edits is written again after a write that failed", "[agent][unsaved_edits]") {
    const CrashedYard Yard;
    YardRun Run(Yard);
    std::filesystem::create_directories(Yard.KeptFile / "in_the_way");
    Run.MovePost(3.0);
    Run.Keep();
    REQUIRE(std::filesystem::is_directory(Yard.KeptFile));

    std::filesystem::remove_all(Yard.KeptFile);
    Run.Keep();
    REQUIRE(std::filesystem::is_regular_file(Yard.KeptFile));
    CHECK(Yard.ReadKept()["scene_path"] == YardPath);
}
