#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/EntityBounds.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Approx;

constexpr std::string_view CratePath = "game://prefabs/crate.prefab.json";
constexpr std::string_view CrateRootUuid = "5d2e8f41-7a3b-4c6d-9e10-2f3a4b5c6d7e";
constexpr std::string_view CrateLidUuid = "9b1c2d3e-4f50-4617-8293-a4b5c6d7e8f9";

[[nodiscard]] core::Json MakeCrate() {
    return {
        {"schema_version", 5},
        {"entities",
         {
             {{"uuid", CrateRootUuid},
              {"name", "Crate"},
              {"components",
               {{"Transform", core::Json::MakeObject()}, {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}}}}},
             {{"uuid", CrateLidUuid},
              {"name", "Lid"},
              {"components",
               {{"Transform", {{"position", {0.0, 1.0, 0.0}}}},
                {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}},
                {"ChildOf", {{"parent", CrateRootUuid}}}}}},
         }},
    };
}

struct CrateGame {
    test::ScopedConsoleSilence Silence;
    test::ScopedTemporaryDirectory GameRoot{"plana_prefab_document"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::AgentDispatcher Dispatcher{Commands, "test"};

    [[nodiscard]] bool Start(runtime::RuntimeConfig Config) {
        std::filesystem::create_directories(GameRoot.Path / "prefabs");
        WriteCrate(MakeCrate());
        Config.GameContentRootDirectory = GameRoot.Path.string();
        Config.CaptureDirectory = (GameRoot.Path / "captures").string();
        return Engine.Initialize(Config).has_value();
    }

    void WriteCrate(const core::Json& Root) const {
        std::ofstream(GameRoot.Path / "prefabs" / "crate.prefab.json") << core::ToCanonicalJsonText(Root);
    }

    [[nodiscard]] core::Json ReadCrate() const {
        std::ifstream Stream(GameRoot.Path / "prefabs" / "crate.prefab.json");
        const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
        const core::Result<core::Json> Parsed = core::Json::Parse(Text);
        return test::ValueOf(Parsed);
    }

    core::Json Run(std::string_view Method, const core::Json& Params) {
        core::Result<core::Json> Done = Dispatcher.InvokeMethod(Method, Params);
        INFO(Method << ": " << (Done ? std::string() : Done.error().Message));
        REQUIRE(Done);
        return *std::move(Done);
    }

    [[nodiscard]] std::string Refusal(std::string_view Method, const core::Json& Params) {
        const core::Result<core::Json> Done = Dispatcher.InvokeMethod(Method, Params);
        INFO(Method << " " << core::ToCompactJsonText(Params));
        REQUIRE_FALSE(Done);
        return Done.error().Message;
    }

    [[nodiscard]] world::EntityId Find(std::string_view UuidText) const {
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(UuidText));
        return Engine.GetWorld().FindEntityByUuid(Id);
    }
};

[[nodiscard]] const core::Json* FindNamed(const core::Json& File, std::string_view Name) {
    for (const core::Json& Entry : File["entities"].Elements()) {
        if (Entry.StringOr("name") == Name) {
            return &Entry;
        }
    }
    return nullptr;
}

}  // namespace

TEST_CASE("scene_load opens a prefab by itself on a stage that scene_save leaves out", "[agent][prefab]") {
    CrateGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-prefab-document")));
    const world::World& World = Game.Engine.GetWorld();
    const core::Json Loaded = Game.Run("scene_load", {{"path", CratePath}});
    CHECK(Loaded.StringOr("prefab_root_uuid") == CrateRootUuid);
    REQUIRE(Game.Engine.FindOpenPrefabRoot() == Game.Find(CrateRootUuid));

    const world::EntityId Camera = world::ChooseActiveCamera(World).Entity;
    REQUIRE(Camera.IsValid());
    CHECK(World.IsSpawnedAtRuntime(Camera));
    CHECK(World.Find<world::DirectionalLightComponent>().IsValid());
    const world::EntityId Floor = World.FindEntityByName("PreviewFloor");
    REQUIRE(Floor.IsValid());
    CHECK(World.Get<world::GlobalTransformComponent>(Floor).Position.Y == Approx(-0.5));

    Game.Run(
        "entity_patch",
        {{"uuid", CrateLidUuid}, {"components", {{"Transform", {{"position", {0.0, 1.5, 0.0}}}}}}}
    );
    const core::Json Handle = Game.Run(
        "entity_spawn",
        {{"name", "Handle"},
         {"components",
          {{"Transform", {{"position", {0.0, 2.0, 0.0}}}}, {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}}}}}
    );
    const auto* const HandleParent = World.TryGet<world::ChildOfComponent>(World.FindEntityByName("Handle"));
    REQUIRE(HandleParent != nullptr);
    CHECK(HandleParent->Parent.Id.ToString() == CrateRootUuid);

    SECTION("saving writes the prefab's own parts only") {
        Game.Run("scene_save", core::Json::MakeObject());
        const core::Json Saved = Game.ReadCrate();
        CHECK(Saved["entities"].Size() == 3u);
        const core::Json* const Lid = FindNamed(Saved, "Lid");
        REQUIRE(Lid != nullptr);
        CHECK(test::ValueOf((*Lid)["components"]["Transform"]["position"][1].AsF64()) == Approx(1.5));
        CHECK(FindNamed(Saved, "Handle") != nullptr);
        CHECK(Game.Engine.GetSceneEdits().IsEmpty());
    }
    SECTION("undo works as in a scene") {
        CHECK(Game.Commands.GetUndoStack().Undo(Game.Engine).Problems.empty());
        CHECK_FALSE(World.FindEntityByName("Handle").IsValid());
    }
    SECTION("Stop keeps unsaved edits and sets the stage again") {
        Game.Run("sim_step", {{"frames", 5}});
        Game.Run("sim_stop", core::Json::MakeObject());
        CHECK(World.FindEntityByName("Handle").IsValid());
        CHECK(World.FindEntityByName("PreviewFloor").IsValid());
        CHECK(Game.Engine.FindOpenPrefabRoot() == Game.Find(CrateRootUuid));
    }
    SECTION("the next scene has no stage left") {
        Game.Run("scene_load", {{"path", "engine://scenes/default_sandbox.scene.json"}});
        CHECK_FALSE(World.FindEntityByName("PreviewFloor").IsValid());
        CHECK_FALSE(Game.Engine.FindOpenPrefabRoot().IsValid());
    }
}

TEST_CASE("A prefab saved by itself reaches the next instance placed in a scene", "[agent][prefab]") {
    CrateGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-prefab-document-library")));
    Game.Run("prefab_spawn", {{"prefab", CratePath}});
    Game.Run("scene_load", {{"path", CratePath}});
    Game.Run(
        "entity_patch",
        {{"uuid", CrateLidUuid}, {"components", {{"Transform", {{"position", {0.0, 3.0, 0.0}}}}}}}
    );
    Game.Run("scene_save", core::Json::MakeObject());

    Game.Engine.ClearWorldScene("yard");
    Game.Run("prefab_spawn", {{"prefab", CratePath}});
    const world::World& World = Game.Engine.GetWorld();
    CHECK(World.Get<world::TransformComponent>(World.FindEntityByName("Lid")).Position.Y == Approx(3.0));
}

TEST_CASE("Edits that would break an open prefab are refused and change nothing", "[agent][prefab]") {
    CrateGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-prefab-document-refusals")));
    Game.Run("scene_load", {{"path", CratePath}});
    const world::World& World = Game.Engine.GetWorld();
    const usize Alive = World.GetAliveEntityCount();
    const std::string FloorUuid = World.GetUuid(World.FindEntityByName("PreviewFloor")).ToString();

    CHECK(Game.Refusal("prefab_spawn", {{"prefab", CratePath}}).contains("cannot hold another prefab"));
    CHECK(Game.Refusal("prefab_create", {{"uuid", CrateLidUuid}, {"path", "game://prefabs/lid.prefab.json"}})
              .contains("cannot hold another prefab"));
    CHECK(Game.Refusal("entity_despawn", {{"uuid", CrateRootUuid}}).contains("exactly one root"));
    CHECK(Game.Refusal("entity_duplicate", {{"uuid", CrateRootUuid}}).contains("exactly one root"));
    CHECK(Game.Refusal(
                  "entity_patch",
                  {{"uuid", CrateRootUuid}, {"components", {{"Transform", {{"position", {1.0, 0.0, 0.0}}}}}}}
    ).contains("each placed instance has its own"));
    CHECK(Game.Refusal("entity_patch", {{"uuid", CrateLidUuid}, {"remove_components", {"ChildOf"}}})
              .contains(std::string(CrateRootUuid)));
    CHECK(Game.Refusal("entity_patch", {{"uuid", CrateLidUuid}, {"components", {{"ChildOf", {{"parent", FloorUuid}}}}}})
              .contains("preview stage"));
    CHECK(World.GetAliveEntityCount() == Alive);
    CHECK(Game.Engine.GetSceneEdits().IsEmpty());
}

TEST_CASE("A file that is not a prefab does not open or reload as one", "[agent][prefab]") {
    CrateGame Game;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-prefab-document-invalid");
    Config.EnableHotReload = true;
    REQUIRE(Game.Start(Config));
    Game.Run("scene_load", {{"path", CratePath}});
    const world::World& World = Game.Engine.GetWorld();

    core::Json TwoRoots = MakeCrate();
    TwoRoots["entities"][1]["components"].Erase("ChildOf");
    Game.WriteCrate(TwoRoots);
    CHECK(Game.Engine.PollHotReload() == 0u);
    CHECK(World.TryGet<world::ChildOfComponent>(Game.Find(CrateLidUuid)) != nullptr);
    CHECK_FALSE(Game.Refusal("scene_load", {{"path", CratePath}}).empty());
    CHECK(World.TryGet<world::ChildOfComponent>(Game.Find(CrateLidUuid)) != nullptr);

    core::Json Raised = MakeCrate();
    Raised["entities"][1]["components"]["Transform"]["position"] = {0.0, 4.0, 0.0};
    Game.WriteCrate(Raised);
    CHECK(Game.Engine.PollHotReload() == 1u);
    CHECK(World.Get<world::TransformComponent>(Game.Find(CrateLidUuid)).Position.Y == Approx(4.0));
    CHECK(World.FindEntityByName("PreviewFloor").IsValid());
}

namespace {

constexpr std::string_view TallCratePath = "game://prefabs/tall_crate.prefab.json";

void StartWithTallCrate(CrateGame& Game) {
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-prefab-variant-document");
    Config.EnableHotReload = true;
    REQUIRE(Game.Start(Config));
    const core::Json Created = Game.Run("prefab_create_variant", {{"base", CratePath}, {"path", TallCratePath}});
    CHECK(Created.StringOr("prefab") == TallCratePath);
}

[[nodiscard]] core::Json ReadTallCrate(const CrateGame& Game) {
    return test::ValueOf(Game.Engine.GetVfs().ReadJson(TallCratePath));
}

void RaiseLidOfBase(const CrateGame& Game, f64 HeightM) {
    core::Json Raised = MakeCrate();
    Raised["entities"][1]["components"]["Transform"]["position"] = {0.0, HeightM, 0.0};
    Game.WriteCrate(Raised);
}

[[nodiscard]] const world::TransformComponent& LidPlace(const CrateGame& Game) {
    return Game.Engine.GetWorld().Get<world::TransformComponent>(Game.Find(CrateLidUuid));
}

}  // namespace

TEST_CASE("prefab_create_variant writes a file that only names its base, and undo removes it", "[agent][prefab]") {
    CrateGame Game;
    StartWithTallCrate(Game);
    CHECK(ReadTallCrate(Game) == world::MakeEmptyPrefabVariant(core::PrefabPath(CratePath)));
    CHECK(Game.Refusal("prefab_create_variant", {{"base", CratePath}, {"path", TallCratePath}}).contains("exists"));
    CHECK(Game.Refusal(
                  "prefab_create_variant",
                  {{"base", "game://prefabs/none.prefab.json"}, {"path", "game://prefabs/other.prefab.json"}}
    )
              .contains("not found"));
    CHECK_FALSE(
        Game.Refusal("prefab_create_variant", {{"base", CratePath}, {"path", "game://scenes/a.scene.json"}}).empty()
    );
    CHECK(Game.Commands.GetUndoStack().Undo(Game.Engine).Problems.empty());
    CHECK_FALSE(std::filesystem::exists(Game.GameRoot.Path / "prefabs" / "tall_crate.prefab.json"));
}

TEST_CASE("A prefab file that cannot be written leaves the undo history as it was", "[agent][prefab]") {
    CrateGame Game;
    StartWithTallCrate(Game);
    REQUIRE(Game.Commands.GetUndoStack().Undo(Game.Engine).Problems.empty());
    std::ofstream(Game.GameRoot.Path / "prefabs" / "not_a_folder") << "a file";

    CHECK_FALSE(Game.Refusal(
                        "prefab_create_variant",
                        {{"base", CratePath}, {"path", "game://prefabs/not_a_folder/other.prefab.json"}}
    )
                    .empty());
    CHECK(Game.Run("edit_history", core::Json::MakeObject())["steps"].IsEmpty());
    Game.Run("edit_redo", core::Json::MakeObject());
    CHECK(ReadTallCrate(Game) == world::MakeEmptyPrefabVariant(core::PrefabPath(CratePath)));
}

TEST_CASE("An open prefab variant shows its base's parts and saves only what differs", "[agent][prefab]") {
    CrateGame Game;
    StartWithTallCrate(Game);
    CHECK(Game.Run("scene_load", {{"path", TallCratePath}}).StringOr("prefab_root_uuid") == CrateRootUuid);
    Game.Run("entity_patch", {{"uuid", CrateLidUuid}, {"components", {{"Transform", {{"scale", {1.0, 2.0, 1.0}}}}}}});

    SECTION("the file holds the changed field, the base stays as it was") {
        Game.Run("scene_save", core::Json::MakeObject());
        const core::Json Saved = ReadTallCrate(Game);
        CHECK(Saved.StringOr("base_prefab") == CratePath);
        REQUIRE(Saved["entities"].Size() == 1u);
        CHECK(Saved["entities"][0].StringOr("name") == "Lid");
        CHECK(Saved["entities"][0]["components"].Size() == 1u);
        CHECK(Saved["entities"][0]["components"]["Transform"].Size() == 1u);
        CHECK(Game.ReadCrate() == MakeCrate());
        CHECK(Game.Engine.GetSceneEdits().IsEmpty());
        CHECK(Game.Engine.PollHotReload() == 0u);
    }
    SECTION("a change of the base file reaches the open variant and keeps its unsaved edit") {
        RaiseLidOfBase(Game, 4.0);
        CHECK(Game.Engine.PollHotReload() == 1u);
        CHECK(LidPlace(Game).Position.Y == Approx(4.0));
        CHECK(LidPlace(Game).Scale.y == Approx(2.0f));
        RaiseLidOfBase(Game, 5.0);
        CHECK(Game.Engine.PollHotReload() == 1u);
        CHECK(LidPlace(Game).Position.Y == Approx(5.0));
    }
    SECTION("Stop brings back the whole variant with its unsaved edit") {
        Game.Run("sim_step", {{"frames", 5}});
        Game.Run("sim_stop", core::Json::MakeObject());
        CHECK(LidPlace(Game).Position.Y == Approx(1.0));
        CHECK(LidPlace(Game).Scale.y == Approx(2.0f));
    }
}

TEST_CASE("An edit of a placed variant is saved into the variant, not into its base", "[agent][prefab]") {
    CrateGame Game;
    StartWithTallCrate(Game);
    Game.Engine.ClearWorldScene("yard");
    Game.Run("prefab_spawn", {{"prefab", CratePath}});
    const core::Json Placed = Game.Run("prefab_spawn", {{"prefab", TallCratePath}});
    const core::Json TallLid = Placed["entity_uuids"][1];
    Game.Run("entity_patch", {{"uuid", TallLid}, {"components", {{"Transform", {{"position", {0.0, 3.0, 0.0}}}}}}});
    std::filesystem::create_directories(Game.GameRoot.Path / "scenes");
    Game.Run("scene_save", {{"path", "game://scenes/yard.scene.json"}});
    CHECK(Game.ReadCrate() == MakeCrate());
    const core::Json Saved = ReadTallCrate(Game);
    REQUIRE(Saved["entities"].Size() == 1u);
    CHECK(Saved["entities"][0]["components"]["Transform"]["position"][1] == 3.0);
}

TEST_CASE("Saving a base that would break its variant is refused and writes nothing", "[agent][prefab]") {
    CrateGame Game;
    StartWithTallCrate(Game);
    Game.Run("scene_load", {{"path", TallCratePath}});
    Game.Run(
        "entity_patch",
        {{"uuid", CrateLidUuid}, {"components", {{"Transform", {{"position", {0.0, 3.0, 0.0}}}}}}}
    );
    Game.Run("scene_save", core::Json::MakeObject());
    Game.Run("scene_load", {{"path", CratePath}});
    Game.Run("entity_despawn", {{"uuid", CrateLidUuid}});
    CHECK(Game.Refusal("scene_save", core::Json::MakeObject()).contains(TallCratePath));
    CHECK(Game.ReadCrate() == MakeCrate());
}

TEST_CASE("render_turnaround needs rendering", "[agent][prefab]") {
    CrateGame Game;
    REQUIRE(Game.Start(test::MakeHeadlessConfig("plana-turnaround-headless")));
    CHECK(Game.Refusal("render_turnaround", {{"path", "capture/crate.png"}}).contains("--render"));
}

TEST_CASE("render_turnaround draws the open prefab from six sides into one PNG", "[agent][render][prefab]") {
    CrateGame Game;
    if (!Game.Start(test::MakeGpuSceneConfig("plana-turnaround", CratePath, 192, 128))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 adapter available; skipping turnaround test");
    }
    const world::World& World = Game.Engine.GetWorld();
    const world::EntityId Camera = world::ChooseActiveCamera(World).Entity;
    const core::WorldPosition64 CameraBefore = World.Get<world::TransformComponent>(Camera).Position;

    const core::Json Sheet = Game.Run("render_turnaround", {{"path", "capture/crate.png"}});
    REQUIRE(Sheet["views"].Size() == 6u);
    CHECK(Sheet["views"][1].StringOr("name") == "front");
    CHECK(test::ValueOf(Sheet["views"][1]["position"][2].AsF64()) < -1.0);
    CHECK(test::ValueOf(Sheet["bounds_max"][1].AsF64()) == Approx(1.5));
    const core::Result<render::ImageRgba8> Image = render::LoadPng(Sheet.StringOr("path"));
    REQUIRE(Image);
    CHECK(Image->Width == 384u);
    CHECK(Image->Height == 256u);
    test::SaveTestImage("render_turnaround", *Image);
    CHECK(World.Get<world::TransformComponent>(Camera).Position.X == CameraBefore.X);

    CHECK_FALSE(Game.Refusal("render_turnaround", {{"path", "../crate.png"}}).empty());
    CHECK(Game.Refusal("render_turnaround", {{"path", "capture/x.png"}, {"uuid", core::Uuid::NewRandom().ToString()}})
              .contains("no alive entity"));
    Game.Engine.ClearWorldScene("empty");
    CHECK(Game.Refusal("render_turnaround", {{"path", "capture/x.png"}}).contains("'uuid'"));
}

TEST_CASE("FrameBounds backs off until the whole box is in view", "[runtime]") {
    const runtime::EntityBounds Box{.Min = {-1.0, 0.0, -1.0}, .Max = {1.0, 2.0, 1.0}};
    const world::TransformComponent View = runtime::FrameBounds(Box, core::DVec3{0.0, 0.0, -1.0}, core::Degrees{60.0f});
    CHECK(View.Position.Y == Approx(1.0));
    CHECK(View.Position.Z == Approx(-Box.GetRadiusM() / 0.5 * 1.05));
    CHECK(View.GetForward().z == Approx(1.0f));
}
