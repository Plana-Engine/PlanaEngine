#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestJsonText.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/render/GoldenImage.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

namespace {

constexpr const char* LampRootUuid = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31";
constexpr const char* LampBulbUuid = "8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c";

[[nodiscard]] plana::core::Json MakeLampPrefab() {
    return {
        {"schema_version", 5},
        {"entities",
         {
             {{"uuid", LampRootUuid},
              {"name", "Lamp"},
              {"components", {{"Transform", plana::core::Json::MakeObject()}}}},
             {{"uuid", LampBulbUuid},
              {"name", "Bulb"},
              {"components",
               {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", LampRootUuid}}}}}},
         }},
    };
}

[[nodiscard]] plana::core::Json Call(plana::agent::AgentDispatcher& Dispatcher, const plana::core::Json& Params) {
    return Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "prefab_spawn"},
        {"params", Params},
    });
}

}  // namespace

TEST_CASE("prefab_spawn places a whole prefab instance and refuses bad spawns without changing the world", "[agent]") {
    using namespace plana;
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << plana::core::ToCanonicalJsonText(MakeLampPrefab());

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    world::World& WorldRef = Engine.GetWorld();
    const usize AliveBefore = WorldRef.GetAliveEntityCount();

    const plana::core::Json Spawned = Call(
        Dispatcher,
        {{"prefab", "game://prefabs/lamp.prefab.json"},
         {"name", "PorchLamp"},
         {"position", {4.0, 0.0, -2.0}},
         {"look_at", {4.0, 0.0, 10.0}}}
    );
    REQUIRE(Spawned.Contains("result"));
    const plana::core::Json& Result = Spawned["result"];
    CHECK(Result["prefab"] == "game://prefabs/lamp.prefab.json");
    REQUIRE(Result["entity_uuids"].Size() == 2u);
    CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);

    const plana::core::Uuid RootUuid =
        plana::test::ValueOf(plana::core::Uuid::Parse(*Result["entity_uuids"][0].AsString()));
    const world::EntityId Root = WorldRef.FindEntityByUuid(RootUuid);
    REQUIRE(Root.IsValid());
    const world::World& ReadWorld = WorldRef;
    const auto* const RootName = ReadWorld.TryGet<world::NameComponent>(Root);
    REQUIRE(RootName != nullptr);
    CHECK(RootName->Name == "PorchLamp");
    const auto* const Marker = ReadWorld.TryGet<world::PrefabComponent>(Root);
    REQUIRE(Marker != nullptr);
    CHECK(Marker->Path.GetPath() == "game://prefabs/lamp.prefab.json");
    const auto* const RootTransform = ReadWorld.TryGet<world::TransformComponent>(Root);
    REQUIRE(RootTransform != nullptr);
    CHECK(RootTransform->Position.X == 4.0);
    CHECK(RootTransform->Position.Z == -2.0);

    const plana::core::Uuid BulbUuid =
        plana::test::ValueOf(plana::core::Uuid::Parse(*Result["entity_uuids"][1].AsString()));
    const world::EntityId Bulb = WorldRef.FindEntityByUuid(BulbUuid);
    REQUIRE(Bulb.IsValid());
    const auto* const BulbParent = ReadWorld.TryGet<world::ChildOfComponent>(Bulb);
    REQUIRE(BulbParent != nullptr);
    CHECK(BulbParent->Parent.Id == RootUuid);
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);

    SECTION("the same root uuid twice spawns nothing") {
        const plana::core::Json Again =
            Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"uuid", RootUuid.ToString()}});
        REQUIRE(Again.Contains("error"));
        CHECK(Again["error"]["message"].AsString()->find("already used by entity 'PorchLamp'") != std::string::npos);
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a missing prefab names the path") {
        const plana::core::Json Missing = Call(Dispatcher, {{"prefab", "game://prefabs/missing.prefab.json"}});
        REQUIRE(Missing.Contains("error"));
        CHECK(Missing["error"]["message"].AsString()->find("missing.prefab.json") != std::string::npos);
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a path outside prefabs/ is refused") {
        const plana::core::Json Outside = Call(Dispatcher, {{"prefab", "game://scenes/lamp.prefab.json"}});
        REQUIRE(Outside.Contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a malformed uuid or position is refused") {
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"uuid", "nope"}}).Contains("error"));
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"position", {1.0, 2.0}}})
                  .Contains("error"));
        CHECK(Call(Dispatcher, plana::core::Json::MakeObject()).Contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("parent attaches a second lamp to the first") {
        const plana::core::Json Child = Call(
            Dispatcher,
            {{"prefab", "game://prefabs/lamp.prefab.json"},
             {"parent", RootUuid.ToString()},
             {"position", {0.0, 2.0, 0.0}}}
        );
        REQUIRE(Child.Contains("result"));
        const plana::core::Uuid ChildUuid =
            plana::test::ValueOf(plana::core::Uuid::Parse(*Child["result"]["entity_uuids"][0].AsString()));
        const auto* const ChildParent = ReadWorld.TryGet<world::ChildOfComponent>(WorldRef.FindEntityByUuid(ChildUuid));
        REQUIRE(ChildParent != nullptr);
        CHECK(ChildParent->Parent.Id == RootUuid);
    }
    SECTION("a bad parent, or parent with look_at, is refused") {
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"parent", "nope"}}).Contains("error"));
        CHECK(Call(
                  Dispatcher,
                  {{"prefab", "game://prefabs/lamp.prefab.json"},
                   {"parent", RootUuid.ToString()},
                   {"look_at", {0.0, 0.0, 1.0}}}
        ).Contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

[[nodiscard]] plana::core::Json MakeVisibleLampPrefab() {
    plana::core::Json Prefab = MakeLampPrefab();
    Prefab["entities"][0]["components"]["Mesh"] = {{"mesh_asset_path", "engine://primitives/box"}};
    Prefab["entities"][1]["components"]["Mesh"] = {{"mesh_asset_path", "engine://primitives/sphere"}};
    return Prefab;
}

[[nodiscard]] plana::core::Json CallThumbnail(
    plana::agent::AgentDispatcher& Dispatcher,
    const plana::core::Json& Params
) {
    return Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "prefab_thumbnail"},
        {"params", Params},
    });
}

}  // namespace

TEST_CASE("prefab_thumbnail needs rendering", "[agent]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-agent-prefab-thumbnail-headless")));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const plana::core::Json Response = CallThumbnail(
        Dispatcher,
        {{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", "capture/thumbnails/lamp.png"}}
    );
    REQUIRE(Response.Contains("error"));
    CHECK(Response["error"]["message"].AsString()->find("--render") != std::string::npos);
    const plana::core::Json NoOutput =
        CallThumbnail(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", ""}});
    REQUIRE(NoOutput.Contains("error"));
    CHECK(NoOutput["error"]["message"].AsString()->find("'capture/thumbnails/") != std::string::npos);
    Engine.Shutdown();
}

TEST_CASE("prefab_thumbnail frames a prefab, saves a PNG and leaves the world as it was", "[agent][render]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;

    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_thumbnail");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json")
        << plana::core::ToCanonicalJsonText(MakeVisibleLampPrefab());
    std::ofstream(GameRoot.Path / "prefabs" / "bare.prefab.json") << plana::core::ToCanonicalJsonText(MakeLampPrefab());
    plana::core::Json Unreadable = MakeVisibleLampPrefab();
    Unreadable["entities"][0]["components"]["Mesh"]["mesh_asset_path"] = "engine://models/no_such_mesh";
    std::ofstream(GameRoot.Path / "prefabs" / "unreadable.prefab.json") << plana::core::ToCanonicalJsonText(Unreadable);

    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig(
        "plana-agent-prefab-thumbnail",
        "engine://editor/scenes/prefab_thumbnail.scene.json",
        128,
        128
    );
    Config.GameContentRootDirectory = GameRoot.Path.string();
    Config.CaptureDirectory = (GameRoot.Path / "captures").string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 adapter available; skipping prefab thumbnail test");
    }
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    world::World& WorldRef = Engine.GetWorld();
    const usize AliveBefore = WorldRef.GetAliveEntityCount();
    const world::EntityId Camera = world::ChooseActiveCamera(Engine.GetWorld()).Entity;
    REQUIRE(Camera.IsValid());
    const plana::core::WorldPosition64 CameraBefore = WorldRef.Get<world::TransformComponent>(Camera).Position;

    const plana::core::Json Response = CallThumbnail(
        Dispatcher,
        {{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", "capture/thumbnails/lamp.png"}}
    );
    REQUIRE(Response.Contains("result"));
    const plana::core::Json& Result = Response["result"];
    CHECK(test::ValueOf(Result["bounds_min"][1].AsF64()) == Catch::Approx(-0.5));
    CHECK(test::ValueOf(Result["bounds_max"][1].AsF64()) == Catch::Approx(1.5));

    const plana::core::Result<plana::render::ImageRgba8> ImageLoaded =
        plana::render::LoadPng(*Result["path"].AsString());
    REQUIRE(ImageLoaded);
    const plana::render::ImageRgba8& Image = *ImageLoaded;
    CHECK(Image.Width == 128u);
    const auto PixelAt = [&Image](u32 X, u32 Y) {
        const usize Offset = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
        return std::array<u8, 3>{Image.Pixels[Offset], Image.Pixels[Offset + 1u], Image.Pixels[Offset + 2u]};
    };
    CHECK(PixelAt(Image.Width / 2u, Image.Height / 2u) != PixelAt(1u, 1u));

    CHECK(WorldRef.GetAliveEntityCount() == AliveBefore);
    const plana::core::WorldPosition64 CameraAfter = WorldRef.Get<world::TransformComponent>(Camera).Position;
    CHECK(CameraAfter.X == CameraBefore.X);
    CHECK(CameraAfter.Y == CameraBefore.Y);
    CHECK(CameraAfter.Z == CameraBefore.Z);

    SECTION("a prefab without a mesh gets a 1 m box around its root") {
        const plana::core::Json Bare = CallThumbnail(
            Dispatcher,
            {{"prefab", "game://prefabs/bare.prefab.json"}, {"path", "capture/thumbnails/bare.png"}}
        );
        REQUIRE(Bare.Contains("result"));
        CHECK(test::ValueOf(Bare["result"]["bounds_max"][1].AsF64()) == Catch::Approx(0.5));
    }
    SECTION("a mesh that cannot be read counts as a 1 m box") {
        const plana::core::Json Unread = CallThumbnail(
            Dispatcher,
            {{"prefab", "game://prefabs/unreadable.prefab.json"}, {"path", "capture/thumbnails/unread.png"}}
        );
        REQUIRE(Unread.Contains("result"));
        CHECK(test::ValueOf(Unread["result"]["bounds_min"][1].AsF64()) == Catch::Approx(-0.5));
    }
    SECTION("bad requests are refused and change nothing") {
        std::filesystem::create_directories(GameRoot.Path / "captures" / "taken.png");
        for (const plana::core::Json& Params : {
                 plana::core::Json{{"prefab", "game://prefabs/lamp.prefab.json"}},
                 plana::core::Json{{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", "../lamp.png"}},
                 plana::core::Json{{"prefab", "game://prefabs/none.prefab.json"}, {"path", "capture/none.png"}},
                 plana::core::Json{{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", "capture/taken.png"}},
                 plana::core::Json{{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", "game://lamp.png"}},
                 plana::core::Json{{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", "capture/lamp.json"}},
             }) {
            INFO(plana::core::ToCompactJsonText(Params));
            CHECK(CallThumbnail(Dispatcher, Params).Contains("error"));
        }
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore);
    }
    SECTION("a scene without a camera is refused") {
        REQUIRE(WorldRef.IsAlive(Camera));
        WorldRef.Despawn(Camera);
        const plana::core::Json NoCamera = CallThumbnail(
            Dispatcher,
            {{"prefab", "game://prefabs/lamp.prefab.json"}, {"path", "capture/thumbnails/lamp.png"}}
        );
        REQUIRE(NoCamera.Contains("error"));
        CHECK(NoCamera["error"]["message"].AsString()->find("camera") != std::string::npos);
    }

    Engine.Shutdown();
}

TEST_CASE("prefab_create saves a selection as a prefab, turns it into an instance, and undo puts it back", "[agent]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_create");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << plana::core::ToCanonicalJsonText(MakeLampPrefab());

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab-create");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("prefab_create");
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    agent::UndoStack& Undo = Commands.GetUndoStack();
    const agent::EditSource Session = agent::EditSource::Agent("test");
    world::World& WorldRef = Engine.GetWorld();

    const world::EntityId Tower = WorldRef.Spawn("Tower");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Tower,
        world::TransformComponent{.Position = plana::core::WorldPosition64{5.0, 0.0, 0.0}}
    );
    const world::EntityId Flag = WorldRef.Spawn("Flag");
    WorldRef.AddOrReplace<world::TransformComponent>(
        Flag,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 3.0, 0.0}}
    );
    WorldRef.AddOrReplace<world::ChildOfComponent>(Flag, world::ChildOfComponent{.Parent = WorldRef.MakeRef(Tower)});
    const world::EntityId Watcher = WorldRef.Spawn("Watcher");
    WorldRef.AddOrReplace<world::DepthOfFieldComponent>(Watcher).FocusTarget = WorldRef.MakeRef(Flag);
    const plana::core::Uuid TowerUuid = WorldRef.GetUuid(Tower);
    const plana::core::Uuid FlagUuid = WorldRef.GetUuid(Flag);
    WorldRef.SyncTransforms();

    const auto Create = [&](const plana::core::Json& Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "prefab_create"},
            {"params", Params},
        });
    };

    const u64 Turn = Undo.BeginGroup(Session);
    const plana::core::Json Created =
        Create({{"uuid", TowerUuid.ToString()}, {"path", "game://prefabs/tower.prefab.json"}});
    Undo.EndGroup(Session);
    REQUIRE(Undo.HasStepOf(Turn));
    REQUIRE(Created.Contains("result"));
    CHECK(std::filesystem::exists(GameRoot.Path / "prefabs" / "tower.prefab.json"));
    REQUIRE(Created["result"]["entity_uuids"].Size() == 2u);

    const world::EntityId Instance = WorldRef.FindEntityByUuid(TowerUuid);
    REQUIRE(Instance.IsValid());
    CHECK(WorldRef.TryGet<world::PrefabComponent>(Instance) != nullptr);
    CHECK(WorldRef.Get<world::NameComponent>(Instance).Name == "Tower");
    CHECK(WorldRef.Get<world::TransformComponent>(Instance).Position.X == 5.0);
    CHECK_FALSE(WorldRef.FindEntityByUuid(FlagUuid).IsValid());
    REQUIRE(world::ListPrefabInstanceMembers(WorldRef, Instance).size() == 1u);
    const world::EntityId Focused = WorldRef.Resolve(WorldRef.Get<world::DepthOfFieldComponent>(Watcher).FocusTarget);
    REQUIRE(Focused.IsValid());
    CHECK(WorldRef.Get<world::NameComponent>(Focused).Name == "Flag");
    CHECK(Engine.GetSceneEdits().FindEntityEdits(WorldRef.GetUuid(Watcher)) != nullptr);
    CHECK(Undo.TryGetNextUndo()->Summarize(Engine).PrefabFileCount == 1u);

    SECTION("refusals change nothing") {
        const usize Alive = WorldRef.GetAliveEntityCount();
        CHECK(Create({{"uuid", TowerUuid.ToString()}, {"path", "game://prefabs/lamp.prefab.json"}}).Contains("error"));
        CHECK(Create({{"uuid", TowerUuid.ToString()}, {"path", "game://prefabs/again.prefab.json"}}).Contains("error"));
        CHECK(Create({{"uuid", "nope"}, {"path", "game://prefabs/x.prefab.json"}}).Contains("error"));
        CHECK(Create({{"uuid", TowerUuid.ToString()}, {"path", "game://scenes/x.json"}}).Contains("error"));
        CHECK(Create({{"uuid", plana::core::Uuid::NewRandom().ToString()}, {"path", "game://prefabs/y.prefab.json"}})
                  .Contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == Alive);
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "prefabs" / "again.prefab.json"));
    }
    SECTION("prefab_unpack leaves plain entities of the scene, and undo makes them an instance again") {
        const plana::core::Uuid Part = world::ListPrefabInstanceMembers(WorldRef, Instance).front();
        const auto Unpack = [&](const plana::core::Uuid& Id) {
            return Dispatcher.InvokeMethod("prefab_unpack", {{"uuid", Id.ToString()}});
        };
        CHECK_FALSE(Unpack(Part));
        REQUIRE(Unpack(TowerUuid));
        CHECK_FALSE(WorldRef.Has<world::PrefabComponent>(Instance));
        const auto* const TowerEdits = Engine.GetSceneEdits().FindEntityEdits(TowerUuid);
        const auto* const PartEdits = Engine.GetSceneEdits().FindEntityEdits(Part);
        REQUIRE((TowerEdits != nullptr && PartEdits != nullptr));
        CHECK_FALSE(TowerEdits->SpawnedEntry["components"].Contains("Prefab"));
        CHECK(PartEdits->SpawnedEntry["name"] == "Flag");
        CHECK(PartEdits->SpawnedEntry["components"]["ChildOf"]["parent"] == TowerUuid.ToString());

        CHECK(Undo.Undo(Engine).Problems.empty());
        CHECK(WorldRef.Has<world::PrefabComponent>(Instance));
        CHECK(world::IsPrefabInstanceMember(WorldRef, WorldRef.FindEntityByUuid(Part)));
        CHECK(Engine.GetSceneEdits().FindEntityEdits(Part) == nullptr);
    }
    SECTION("undo takes away the folders that the file needed") {
        REQUIRE_FALSE(Create({{"uuid", WorldRef.GetUuid(Watcher).ToString()},
                              {"path", "game://prefabs/a/b/w.prefab.json"}})
                          .Contains("result"));
        WorldRef.Remove<world::DepthOfFieldComponent>(Watcher);
        REQUIRE(Create({{"uuid", WorldRef.GetUuid(Watcher).ToString()}, {"path", "game://prefabs/a/b/w.prefab.json"}})
                    .Contains("result"));
        CHECK(std::filesystem::exists(GameRoot.Path / "prefabs" / "a" / "b"));
        CHECK(Undo.Undo(Engine).Problems.empty());
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "prefabs" / "a"));
        CHECK(std::filesystem::exists(GameRoot.Path / "prefabs"));
    }
    SECTION("undo of a file that cannot be read says so and leaves it") {
        const std::filesystem::path File = GameRoot.Path / "prefabs" / "tower.prefab.json";
        std::filesystem::remove(File);
        std::filesystem::create_directory(File);
        const agent::UndoResult Undone = Undo.Undo(Engine);
        REQUIRE_FALSE(Undone.Problems.empty());
        CHECK(Undone.Problems.front().contains("cannot be opened"));
        CHECK(std::filesystem::is_directory(File));
    }
    SECTION("undo deletes the file and brings back the tower and its flag") {
        const agent::UndoResult Undone = Undo.Undo(Engine);
        CHECK(Undone.Problems.empty());
        CHECK(Undone.PrefabFilesRestored == 1u);
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "prefabs" / "tower.prefab.json"));
        const world::EntityId Back = WorldRef.FindEntityByUuid(TowerUuid);
        REQUIRE(Back.IsValid());
        CHECK(WorldRef.TryGet<world::PrefabComponent>(Back) == nullptr);
        const world::EntityId FlagBack = WorldRef.FindEntityByUuid(FlagUuid);
        REQUIRE(FlagBack.IsValid());
        CHECK(WorldRef.Get<world::ChildOfComponent>(FlagBack).Parent.Id == TowerUuid);
        CHECK(WorldRef.Get<world::DepthOfFieldComponent>(Watcher).FocusTarget.Id == FlagUuid);
        CHECK(WorldRef.GetAliveEntityCount() == 3u);
    }

    Engine.Shutdown();
}

TEST_CASE("scene_save writes edits made inside a prefab instance into the prefab, for every instance", "[agent]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_patch_back");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    const std::filesystem::path LampFile = GameRoot.Path / "prefabs" / "lamp.prefab.json";
    std::ofstream(LampFile) << plana::core::ToCanonicalJsonText(MakeLampPrefab());
    const auto ReadJson = [](const std::filesystem::path& Path) {
        return plana::test::ReadJsonFile(Path);
    };

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab-patch-back");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("patch_back");
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    agent::UndoStack& Undo = Commands.GetUndoStack();
    const agent::EditSource Session = agent::EditSource::Agent("test");
    world::World& WorldRef = Engine.GetWorld();
    const auto Request = [&](const char* Method, const plana::core::Json& Params) {
        return Dispatcher.ExecuteRequest({{"jsonrpc", "2.0"}, {"id", 1}, {"method", Method}, {"params", Params}});
    };

    const plana::core::Json First = Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}});
    const plana::core::Json Second =
        Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"position", {6.0, 0.0, 0.0}}});
    REQUIRE(First.Contains("result"));
    REQUIRE(Second.Contains("result"));
    const std::string FirstRoot = *First["result"]["entity_uuids"][0].AsString();
    const std::string FirstBulb = *First["result"]["entity_uuids"][1].AsString();
    const plana::core::Uuid SecondBulbUuid =
        plana::test::ValueOf(plana::core::Uuid::Parse(*Second["result"]["entity_uuids"][1].AsString()));
    const auto SecondBulbHeight = [&] {
        const world::EntityId Bulb = WorldRef.FindEntityByUuid(SecondBulbUuid);
        const auto* const Placement = std::as_const(WorldRef).TryGet<world::TransformComponent>(Bulb);
        return Placement != nullptr ? Placement->Position.Y : -1.0;
    };

    const u64 Turn = Undo.BeginGroup(Session);
    const plana::core::Json Patched = Request(
        "entity_patch",
        {{"uuid", FirstBulb}, {"components", {{"Transform", {{"position", {0.0, 2.0, 0.0}}}}}}}
    );
    REQUIRE(Patched.Contains("result"));
    CHECK(Patched["result"]["prefab_instance"]["prefab"] == "game://prefabs/lamp.prefab.json");
    CHECK(Patched["result"]["prefab_instance"]["live_instances"] == 2);
    CHECK(Patched["result"]["prefab_instance"]["root_uuid"] == FirstRoot);
    CHECK(SecondBulbHeight() == 1.0);

    SECTION("the prefab takes the edits, every instance follows, the scene keeps only the root's placement") {
        REQUIRE(Request(
                    "entity_patch",
                    {{"uuid", FirstRoot},
                     {"components",
                      {{"Camera", plana::core::Json::MakeObject()},
                       {"DepthOfField", {{"focus_target", FirstBulb}}},
                       {"Transform", {{"position", {1.0, 0.0, 0.0}}}}}}}
        ).Contains("result"));
        const plana::core::Json Saved = Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}});
        Undo.EndGroup(Session);
        REQUIRE(Undo.HasStepOf(Turn));
        REQUIRE(Saved.Contains("result"));
        REQUIRE(Saved["result"]["prefabs"].Size() == 1u);
        CHECK(Saved["result"]["prefabs"][0]["path"] == "game://prefabs/lamp.prefab.json");
        CHECK(Saved["result"]["prefabs"][0]["live_instances"] == 2);

        const plana::core::Json Lamp = ReadJson(LampFile);
        REQUIRE(Lamp["entities"].Size() == 2u);
        CHECK(Lamp["entities"][1]["components"]["Transform"]["position"][1] == 2.0);
        CHECK(
            Lamp["entities"][0]["components"]["DepthOfField"]["focus_target"] == "Bulb"
        );  // an entity of the file by name
        CHECK(Lamp["entities"][0]["components"]["Transform"].IsEmpty());
        CHECK(SecondBulbHeight() == 2.0);

        const plana::core::Json Scene = ReadJson(GameRoot.Path / "scenes" / "lamps.scene.json");
        REQUIRE(Scene["entities"].Size() == 2u);
        for (const plana::core::Json& Entry : Scene["entities"].Elements()) {
            CHECK_FALSE(Entry["components"].Contains("DepthOfField"));
            if (Entry["uuid"] == FirstRoot) {
                CHECK(Entry["components"]["Transform"]["position"][0] == 1.0);
            }
        }
        CHECK(Engine.GetSceneEdits().IsEmpty() == false);  // saved to a new file: the scene edits stay

        const agent::UndoResult Undone = Undo.Undo(Engine);
        CHECK(Undone.PrefabFilesRestored == 1u);
        CHECK(ReadJson(LampFile)["entities"][1]["components"]["Transform"]["position"][1] == 1.0);
    }
    SECTION("deleting a part removes it from the prefab and from every instance") {
        REQUIRE(Request("entity_despawn", {{"uuid", FirstBulb}}).Contains("result"));
        REQUIRE(Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}}).Contains("result"));
        Undo.EndGroup(Session);
        REQUIRE(Undo.HasStepOf(Turn));
        CHECK(ReadJson(LampFile)["entities"].Size() == 1u);
        CHECK_FALSE(WorldRef.FindEntityByUuid(SecondBulbUuid).IsValid());
    }
    SECTION("the instance an entity belongs to") {
        const plana::core::Uuid RootUuid = plana::test::ValueOf(plana::core::Uuid::Parse(FirstRoot));
        const world::EntityId Root = WorldRef.FindEntityByUuid(RootUuid);
        const world::PrefabInstanceInfo Info = plana::test::ValueOf(world::FindPrefabInstanceOf(WorldRef, Root));
        CHECK(Info.Root == Root);
        CHECK(Info.LiveInstanceCount == 2u);
        const world::EntityId Sign = WorldRef.Spawn("Sign");
        WorldRef.AddOrReplace<world::ChildOfComponent>(Sign, world::ChildOfComponent{.Parent = WorldRef.MakeRef(Root)});
        CHECK_FALSE(world::FindPrefabInstanceOf(WorldRef, Sign).has_value());
        CHECK_FALSE(world::FindPrefabInstanceOf(WorldRef, WorldRef.Spawn("Loose")).has_value());
        CHECK_FALSE(world::FindPrefabInstanceOf(WorldRef, world::EntityId{}).has_value());
        Undo.EndGroup(Session);
        REQUIRE(Undo.HasStepOf(Turn));
    }
    SECTION("a prefab file that cannot take the edits refuses the save") {
        plana::core::Json NoBulb = MakeLampPrefab();
        NoBulb["entities"].EraseElement(1);
        for (const std::string& Text : {plana::core::ToCompactJsonText(NoBulb), std::string("{"), std::string()}) {
            if (Text.empty()) {
                std::filesystem::remove(LampFile);
            } else {
                std::ofstream(LampFile) << Text;
            }
            const plana::core::Json Saved = Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}});
            REQUIRE(Saved.Contains("error"));
            CHECK(Saved["error"]["message"].AsString()->find("lamp.prefab.json") != std::string::npos);
        }
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "scenes" / "lamps.scene.json"));
        Undo.EndGroup(Session);
        REQUIRE(Undo.HasStepOf(Turn));
    }
    SECTION("a link out of the instance is refused at once") {
        const world::EntityId Outside = WorldRef.Spawn("Beacon");
        const plana::core::Json Linked = Request(
            "entity_patch",
            {{"uuid", FirstBulb},
             {"components",
              {{"Camera", plana::core::Json::MakeObject()},
               {"DepthOfField", {{"focus_target", WorldRef.GetUuid(Outside).ToString()}}}}}}
        );
        Undo.EndGroup(Session);
        REQUIRE(Linked.Contains("error"));
        CHECK(Linked["error"]["message"].AsString()->find("lamp.prefab.json") != std::string::npos);
        CHECK(Linked["error"]["message"].AsString()->find("DepthOfField.focus_target") != std::string::npos);
        const plana::core::Json Saved = Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}});
        CHECK(Saved.Contains("result"));
        CHECK_FALSE(ReadJson(LampFile)["entities"][1]["components"].Contains("DepthOfField"));
    }

    Engine.Shutdown();
}

TEST_CASE("entity_duplicate makes another instance of a prefab and refuses a part of one", "[agent][undo]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_duplicate");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << core::ToCanonicalJsonText(MakeLampPrefab());
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab-duplicate");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("duplicate");
    agent::EditorCommandRegistry Commands(Engine);
    const agent::EditSource Person = agent::EditSource::Person();
    const world::World& WorldRef = Engine.GetWorld();

    const core::Result<core::Json> Spawned =
        Commands.Invoke("prefab_spawn", {{"prefab", "game://prefabs/lamp.prefab.json"}}, Person);
    REQUIRE(Spawned.has_value());
    const std::string Root = *(*Spawned)["entity_uuids"][0].AsString();
    const std::string Bulb = *(*Spawned)["entity_uuids"][1].AsString();
    CHECK_FALSE(Commands.Invoke("entity_duplicate", {{"uuid", Bulb}}, Person).has_value());

    const usize EditedBefore = Engine.GetSceneEdits().GetEntityCount();
    const core::Result<core::Json> Copied = Commands.Invoke("entity_duplicate", {{"uuid", Root}}, Person);
    REQUIRE(Copied.has_value());
    REQUIRE((*Copied)["entity_uuids"].Size() == 2u);
    const core::Uuid CopyId = test::ValueOf(core::Uuid::Parse(*(*Copied)["entity_uuids"][0].AsString()));
    const std::vector<core::Uuid> Members =
        world::ListPrefabInstanceMembers(WorldRef, WorldRef.FindEntityByUuid(CopyId));
    REQUIRE(Members.size() == 1u);
    CHECK(Members.front().ToString() == *(*Copied)["entity_uuids"][1].AsString());
    CHECK(WorldRef.IsAlive(WorldRef.FindEntityByUuid(Members.front())));
    // The scene names only the new instance's root; the prefab file brings the rest.
    CHECK(Engine.GetSceneEdits().GetEntityCount() == EditedBefore + 1u);
    Engine.Shutdown();
}

TEST_CASE("One prefab instance's edit is saved or discarded without the other instance's", "[agent][undo]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_one_change");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    const std::filesystem::path LampFile = GameRoot.Path / "prefabs" / "lamp.prefab.json";
    std::ofstream(LampFile) << plana::core::ToCanonicalJsonText(MakeLampPrefab());

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab-one-change");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("one_change");
    agent::EditorCommandRegistry Commands(Engine);
    const agent::EditSource Person = agent::EditSource::Person();
    const auto Run = [&](const char* Name, const plana::core::Json& Params) {
        plana::core::Result<plana::core::Json> Done = Commands.Invoke(Name, Params, Person);
        INFO(Name << ": " << (Done ? "" : Done.error().Message));
        REQUIRE(Done.has_value());
        return *std::move(Done);
    };
    const plana::core::Json Lamp{{"prefab", "game://prefabs/lamp.prefab.json"}};
    const std::string FirstBulb = *Run("prefab_spawn", Lamp)["entity_uuids"][1].AsString();
    const std::string SecondBulb = *Run("prefab_spawn", Lamp)["entity_uuids"][1].AsString();
    Run("scene_save", {{"path", "game://scenes/lamps.scene.json"}});
    REQUIRE(Engine.LoadScene("game://scenes/lamps.scene.json"));
    const auto SetPosition = [&](const std::string& Bulb, f64 Height) {
        Run("entity_patch", {{"uuid", Bulb}, {"components", {{"Transform", {{"position", {0.0, Height, 0.0}}}}}}});
    };
    const auto HeightOf = [&](const std::string& Bulb) {
        const plana::core::Uuid Id = plana::test::ValueOf(plana::core::Uuid::Parse(Bulb));
        const world::World& World = Engine.GetWorld();
        return World.Get<world::TransformComponent>(World.FindEntityByUuid(Id)).Position.Y;
    };
    SetPosition(FirstBulb, 2.0);
    SetPosition(SecondBulb, 3.0);

    const plana::core::Json Listed = Run("scene_changes", plana::core::Json::MakeObject());
    REQUIRE(Listed["entities"].Size() == 2u);
    CHECK(Listed["entities"][0]["prefab"] == "game://prefabs/lamp.prefab.json");

    SECTION("save") {
        Run("scene_save", {{"uuids", {FirstBulb}}});
        CHECK(HeightOf(FirstBulb) == 2.0);
        CHECK(HeightOf(SecondBulb) == 3.0);
        CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
        // Discarded, the second takes what the first saved into their prefab.
        Run("scene_discard", {{"uuids", {SecondBulb}}});
        CHECK(HeightOf(SecondBulb) == 2.0);
    }
    SECTION("discard") {
        Run("scene_discard", {{"uuids", {FirstBulb}}});
        CHECK(HeightOf(FirstBulb) == 1.0);
        CHECK(HeightOf(SecondBulb) == 3.0);
        CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
    }
    Engine.Shutdown();
}

TEST_CASE("A part deleted from a prefab instance before Play stays deleted after Stop", "[agent][play_stop]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_deleted_part");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::filesystem::create_directories(GameRoot.Path / "scenes");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << core::ToCanonicalJsonText(MakeLampPrefab());

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab-deleted-part");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("deleted_part");
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Request = [&](const char* Method, const core::Json& Params) {
        return Dispatcher.ExecuteRequest({{"jsonrpc", "2.0"}, {"id", 1}, {"method", Method}, {"params", Params}});
    };

    const core::Json Lamp = Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}});
    REQUIRE(Lamp.Contains("result"));
    const std::string Bulb = *Lamp["result"]["entity_uuids"][1].AsString();
    const core::Uuid BulbUuid = test::ValueOf(core::Uuid::Parse(Bulb));
    REQUIRE(Request("scene_save", {{"path", "game://scenes/lamp.scene.json"}}).Contains("result"));
    REQUIRE(Engine.LoadScene("game://scenes/lamp.scene.json"));
    REQUIRE(Engine.GetWorld().FindEntityByUuid(BulbUuid).IsValid());

    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(2) == 2u);
    REQUIRE(Request("entity_despawn", {{"uuid", Bulb}}).Contains("result"));
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(5) == 5u);
    REQUIRE(Engine.HasPlayStarted());

    const core::Json Stopped = Request("sim_stop", core::Json::MakeObject());
    REQUIRE(Stopped.Contains("result"));
    REQUIRE(Stopped["result"]["stopped"] == true);
    CHECK(Stopped["result"]["skipped_edit_entities"].IsEmpty());
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);
    CHECK_FALSE(Engine.GetWorld().FindEntityByUuid(BulbUuid).IsValid());

    Engine.Shutdown();
}
