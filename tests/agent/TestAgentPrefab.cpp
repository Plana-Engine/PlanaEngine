#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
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

// prefab_spawn: an agent places a whole prefab instance, checked first, all or nothing. prefab_thumbnail renders one.

namespace {

constexpr const char* LampRootUuid = "3a0c6f1e-2b7d-4e59-8c14-6d2f9a0b7e31";
constexpr const char* LampBulbUuid = "8e4b1d2c-5f6a-4b7e-9d03-1c2e3f4a5b6c";

// A lamp: a post and a bulb one meter above it.
[[nodiscard]] nlohmann::json MakeLampPrefab() {
    return {
        {"schema_version", 5},
        {"entities",
         {
             {{"uuid", LampRootUuid}, {"name", "Lamp"}, {"components", {{"Transform", nlohmann::json::object()}}}},
             {{"uuid", LampBulbUuid},
              {"name", "Bulb"},
              {"components",
               {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", LampRootUuid}}}}}},
         }},
    };
}

[[nodiscard]] nlohmann::json Call(plana::agent::AgentDispatcher& Dispatcher, const nlohmann::json& Params) {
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
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << MakeLampPrefab().dump(2);

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    agent::AgentDispatcher Dispatcher(Engine);
    world::World& WorldRef = Engine.GetWorld();
    const usize AliveBefore = WorldRef.GetAliveEntityCount();

    const nlohmann::json Spawned = Call(
        Dispatcher,
        {{"prefab", "game://prefabs/lamp.prefab.json"},
         {"name", "PorchLamp"},
         {"position", {4.0, 0.0, -2.0}},
         {"look_at", {4.0, 0.0, 10.0}}}
    );
    REQUIRE(Spawned.contains("result"));
    const nlohmann::json& Result = Spawned["result"];
    CHECK(Result["prefab"] == "game://prefabs/lamp.prefab.json");
    REQUIRE(Result["entity_uuids"].size() == 2u);
    CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);

    core::Uuid RootUuid;
    REQUIRE(core::Uuid::TryParse(Result["entity_uuids"][0].get<std::string>(), RootUuid));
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

    core::Uuid BulbUuid;
    REQUIRE(core::Uuid::TryParse(Result["entity_uuids"][1].get<std::string>(), BulbUuid));
    const world::EntityId Bulb = WorldRef.FindEntityByUuid(BulbUuid);
    REQUIRE(Bulb.IsValid());
    const auto* const BulbParent = ReadWorld.TryGet<world::ChildOfComponent>(Bulb);
    REQUIRE(BulbParent != nullptr);
    CHECK(BulbParent->Parent.Id == RootUuid);
    // Only the instance root is an authored spawn: the scene file lists roots, loading brings in the rest.
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);

    SECTION("the same root uuid twice spawns nothing") {
        const nlohmann::json Again =
            Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"uuid", RootUuid.ToString()}});
        REQUIRE(Again.contains("error"));
        CHECK(
            Again["error"]["message"].get<std::string>().find("already used by entity 'PorchLamp'") != std::string::npos
        );
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a missing prefab names the path") {
        const nlohmann::json Missing = Call(Dispatcher, {{"prefab", "game://prefabs/missing.prefab.json"}});
        REQUIRE(Missing.contains("error"));
        CHECK(Missing["error"]["message"].get<std::string>().find("missing.prefab.json") != std::string::npos);
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a path outside prefabs/ is refused") {
        const nlohmann::json Outside = Call(Dispatcher, {{"prefab", "game://scenes/lamp.prefab.json"}});
        REQUIRE(Outside.contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("a malformed uuid or position is refused") {
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"uuid", "nope"}}).contains("error"));
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"position", {1.0, 2.0}}})
                  .contains("error"));
        CHECK(Call(Dispatcher, nlohmann::json::object()).contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }
    SECTION("parent attaches a second lamp to the first") {
        const nlohmann::json Child = Call(
            Dispatcher,
            {{"prefab", "game://prefabs/lamp.prefab.json"},
             {"parent", RootUuid.ToString()},
             {"position", {0.0, 2.0, 0.0}}}
        );
        REQUIRE(Child.contains("result"));
        core::Uuid ChildUuid;
        REQUIRE(core::Uuid::TryParse(Child["result"]["entity_uuids"][0].get<std::string>(), ChildUuid));
        const auto* const ChildParent = ReadWorld.TryGet<world::ChildOfComponent>(WorldRef.FindEntityByUuid(ChildUuid));
        REQUIRE(ChildParent != nullptr);
        CHECK(ChildParent->Parent.Id == RootUuid);
    }
    SECTION("a bad parent, or parent with look_at, is refused") {
        CHECK(Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"parent", "nope"}}).contains("error"));
        CHECK(Call(
                  Dispatcher,
                  {{"prefab", "game://prefabs/lamp.prefab.json"},
                   {"parent", RootUuid.ToString()},
                   {"look_at", {0.0, 0.0, 1.0}}}
        ).contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore + 2u);
    }

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

namespace {

// A lamp with something to see: a box post and a sphere bulb one meter above it.
[[nodiscard]] nlohmann::json MakeVisibleLampPrefab() {
    nlohmann::json Prefab = MakeLampPrefab();
    Prefab["entities"][0]["components"]["StaticMesh"] = {{"mesh_asset_path", "engine://primitives/box"}};
    Prefab["entities"][1]["components"]["StaticMesh"] = {{"mesh_asset_path", "engine://primitives/sphere"}};
    return Prefab;
}

[[nodiscard]] nlohmann::json CallThumbnail(plana::agent::AgentDispatcher& Dispatcher, const nlohmann::json& Params) {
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
    agent::AgentDispatcher Dispatcher(Engine);
    const nlohmann::json Response = CallThumbnail(
        Dispatcher,
        {{"prefab", "game://prefabs/lamp.prefab.json"}, {"output_path", "captures/thumbnails/lamp.png"}}
    );
    REQUIRE(Response.contains("error"));
    CHECK(Response["error"]["message"].get<std::string>().find("--render") != std::string::npos);
    Engine.Shutdown();
}

TEST_CASE("prefab_thumbnail frames a prefab, saves a PNG and leaves the world as it was", "[agent][render]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;

    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_thumbnail");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << MakeVisibleLampPrefab().dump(2);
    // No mesh at all, and a mesh that cannot be read.
    std::ofstream(GameRoot.Path / "prefabs" / "bare.prefab.json") << MakeLampPrefab().dump(2);
    nlohmann::json Unreadable = MakeVisibleLampPrefab();
    Unreadable["entities"][0]["components"]["StaticMesh"]["mesh_asset_path"] = "engine://models/no_such_mesh";
    std::ofstream(GameRoot.Path / "prefabs" / "unreadable.prefab.json") << Unreadable.dump(2);

    runtime::RuntimeConfig Config = test::MakeGpuSceneConfig(
        "plana-agent-prefab-thumbnail",
        "engine://scenes/prefab_thumbnail.scene.json",
        128,
        128
    );
    Config.GameContentRootDirectory = GameRoot.Path.string();
    Config.CaptureDirectory = (GameRoot.Path / "captures").string();
    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 adapter available; skipping prefab thumbnail test");
    }
    agent::AgentDispatcher Dispatcher(Engine);
    world::World& WorldRef = Engine.GetWorld();
    const usize AliveBefore = WorldRef.GetAliveEntityCount();
    const world::EntityId Camera = world::SelectActiveCamera(Engine.GetWorld()).Entity;
    REQUIRE(Camera.IsValid());
    const core::WorldPosition64 CameraBefore = WorldRef.TryGet<world::TransformComponent>(Camera)->Position;

    const nlohmann::json Response = CallThumbnail(
        Dispatcher,
        {{"prefab", "game://prefabs/lamp.prefab.json"}, {"output_path", "captures/thumbnails/lamp.png"}}
    );
    REQUIRE(Response.contains("result"));
    const nlohmann::json& Result = Response["result"];
    // The post's box and the bulb's sphere one meter above it.
    CHECK(Result["bounds_min"][1].get<f64>() == Catch::Approx(-0.5));
    CHECK(Result["bounds_max"][1].get<f64>() == Catch::Approx(1.5));

    render::ImageRgba8 Image{};
    REQUIRE(render::LoadPng(Result["output_path"].get<std::string>(), Image));
    CHECK(Image.Width == 128u);
    // The prefab fills the middle: the center pixel is not the sky seen in the corner.
    const auto PixelAt = [&Image](u32 X, u32 Y) {
        const usize Offset = ((static_cast<usize>(Y) * Image.Width) + X) * 4u;
        return std::array<u8, 3>{Image.Pixels[Offset], Image.Pixels[Offset + 1u], Image.Pixels[Offset + 2u]};
    };
    CHECK(PixelAt(Image.Width / 2u, Image.Height / 2u) != PixelAt(1u, 1u));

    CHECK(WorldRef.GetAliveEntityCount() == AliveBefore);
    const core::WorldPosition64 CameraAfter = WorldRef.TryGet<world::TransformComponent>(Camera)->Position;
    CHECK(CameraAfter.X == CameraBefore.X);
    CHECK(CameraAfter.Y == CameraBefore.Y);
    CHECK(CameraAfter.Z == CameraBefore.Z);

    SECTION("a prefab without a mesh gets a 1 m box around its root") {
        const nlohmann::json Bare = CallThumbnail(
            Dispatcher,
            {{"prefab", "game://prefabs/bare.prefab.json"}, {"output_path", "captures/thumbnails/bare.png"}}
        );
        REQUIRE(Bare.contains("result"));
        CHECK(Bare["result"]["bounds_max"][1].get<f64>() == Catch::Approx(0.5));
    }
    SECTION("a mesh that cannot be read counts as a 1 m box") {
        const nlohmann::json Unread = CallThumbnail(
            Dispatcher,
            {{"prefab", "game://prefabs/unreadable.prefab.json"}, {"output_path", "captures/thumbnails/unread.png"}}
        );
        REQUIRE(Unread.contains("result"));
        CHECK(Unread["result"]["bounds_min"][1].get<f64>() == Catch::Approx(-0.5));
    }
    SECTION("bad requests are refused and change nothing") {
        std::filesystem::create_directories(GameRoot.Path / "captures" / "taken.png");
        for (const nlohmann::json& Params : {
                 nlohmann::json{{"prefab", "game://prefabs/lamp.prefab.json"}},
                 nlohmann::json{{"prefab", "game://prefabs/lamp.prefab.json"}, {"output_path", "../lamp.png"}},
                 nlohmann::json{{"prefab", "game://prefabs/none.prefab.json"}, {"output_path", "captures/none.png"}},
                 nlohmann::json{{"prefab", "game://prefabs/lamp.prefab.json"}, {"output_path", "captures/taken.png"}},
             }) {
            INFO(Params.dump());
            CHECK(CallThumbnail(Dispatcher, Params).contains("error"));
        }
        CHECK(WorldRef.GetAliveEntityCount() == AliveBefore);
    }
    SECTION("a scene without a camera is refused") {
        REQUIRE(WorldRef.Despawn(Camera));
        const nlohmann::json NoCamera = CallThumbnail(
            Dispatcher,
            {{"prefab", "game://prefabs/lamp.prefab.json"}, {"output_path", "captures/thumbnails/lamp.png"}}
        );
        REQUIRE(NoCamera.contains("error"));
        CHECK(NoCamera["error"]["message"].get<std::string>().find("camera") != std::string::npos);
    }

    Engine.Shutdown();
}

TEST_CASE("prefab_create saves a selection as a prefab, turns it into an instance, and undo puts it back", "[agent]") {
    using namespace plana;
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory GameRoot("plana_agent_prefab_create");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    std::ofstream(GameRoot.Path / "prefabs" / "lamp.prefab.json") << MakeLampPrefab().dump(2);

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab-create");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("prefab_create");
    agent::AgentDispatcher Dispatcher(Engine);
    agent::AgentUndoJournal Journal;
    Dispatcher.SetUndoJournal(&Journal);
    world::World& WorldRef = Engine.GetWorld();

    // A tower with a flag on top, placed and named in the scene.
    const world::EntityId Tower = WorldRef.Spawn("Tower");
    WorldRef.AddOrReplace<world::TransformComponent>(Tower).Position = core::WorldPosition64{5.0, 0.0, 0.0};
    const world::EntityId Flag = WorldRef.Spawn("Flag");
    WorldRef.AddOrReplace<world::TransformComponent>(Flag).Position = core::WorldPosition64{0.0, 3.0, 0.0};
    WorldRef.AddOrReplace<world::ChildOfComponent>(Flag).Parent = WorldRef.MakeRef(Tower);
    const core::Uuid TowerUuid = WorldRef.GetUuid(Tower);
    const core::Uuid FlagUuid = WorldRef.GetUuid(Flag);
    WorldRef.SyncTransforms();

    const auto Create = [&](const nlohmann::json& Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "prefab_create"},
            {"params", Params},
        });
    };

    Journal.BeginTurn(Engine);
    const nlohmann::json Created =
        Create({{"uuid", TowerUuid.ToString()}, {"path", "game://prefabs/tower.prefab.json"}});
    REQUIRE(Journal.EndTurn());
    REQUIRE(Created.contains("result"));
    CHECK(std::filesystem::exists(GameRoot.Path / "prefabs" / "tower.prefab.json"));
    REQUIRE(Created["result"]["entity_uuids"].size() == 2u);

    // The tower is now an instance: same uuid, name and place; the flag is an instance member with a new uuid.
    const world::EntityId Instance = WorldRef.FindEntityByUuid(TowerUuid);
    REQUIRE(Instance.IsValid());
    CHECK(WorldRef.TryGet<world::PrefabComponent>(Instance) != nullptr);
    CHECK(WorldRef.TryGet<world::NameComponent>(Instance)->Name == "Tower");
    CHECK(WorldRef.TryGet<world::TransformComponent>(Instance)->Position.X == 5.0);
    CHECK_FALSE(WorldRef.FindEntityByUuid(FlagUuid).IsValid());
    REQUIRE(world::ListPrefabInstanceMembers(WorldRef, Instance).size() == 1u);
    CHECK(Journal.GetLastTurnSummary().PrefabFileCount == 1u);

    SECTION("refusals change nothing") {
        const usize Alive = WorldRef.GetAliveEntityCount();
        // An existing file, an entity already in an instance, a bad uuid, a bad path.
        CHECK(Create({{"uuid", TowerUuid.ToString()}, {"path", "game://prefabs/lamp.prefab.json"}}).contains("error"));
        CHECK(Create({{"uuid", TowerUuid.ToString()}, {"path", "game://prefabs/again.prefab.json"}}).contains("error"));
        CHECK(Create({{"uuid", "nope"}, {"path", "game://prefabs/x.prefab.json"}}).contains("error"));
        CHECK(Create({{"uuid", TowerUuid.ToString()}, {"path", "game://scenes/x.json"}}).contains("error"));
        CHECK(Create({{"uuid", core::Uuid::NewRandom().ToString()}, {"path", "game://prefabs/y.prefab.json"}})
                  .contains("error"));
        CHECK(WorldRef.GetAliveEntityCount() == Alive);
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "prefabs" / "again.prefab.json"));
    }
    SECTION("undo deletes the file and brings back the tower and its flag") {
        const agent::AgentUndoResult Undone = Journal.UndoLastTurn(Engine);
        CHECK(Undone.Problems.empty());
        CHECK(Undone.PrefabFilesRestored == 1u);
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "prefabs" / "tower.prefab.json"));
        const world::EntityId Back = WorldRef.FindEntityByUuid(TowerUuid);
        REQUIRE(Back.IsValid());
        CHECK(WorldRef.TryGet<world::PrefabComponent>(Back) == nullptr);
        const world::EntityId FlagBack = WorldRef.FindEntityByUuid(FlagUuid);
        REQUIRE(FlagBack.IsValid());
        CHECK(WorldRef.TryGet<world::ChildOfComponent>(FlagBack)->Parent.Id == TowerUuid);
        CHECK(WorldRef.GetAliveEntityCount() == 2u);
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
    std::ofstream(LampFile) << MakeLampPrefab().dump(2);
    const auto ReadJson = [](const std::filesystem::path& Path) {
        return nlohmann::json::parse(std::ifstream(Path), nullptr, false);
    };

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-agent-prefab-patch-back");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("patch_back");
    agent::AgentDispatcher Dispatcher(Engine);
    agent::AgentUndoJournal Journal;
    Dispatcher.SetUndoJournal(&Journal);
    world::World& WorldRef = Engine.GetWorld();
    const auto Request = [&](const char* Method, const nlohmann::json& Params) {
        return Dispatcher.ExecuteRequest({{"jsonrpc", "2.0"}, {"id", 1}, {"method", Method}, {"params", Params}});
    };

    // Two lamps; the first one is edited.
    const nlohmann::json First = Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}});
    const nlohmann::json Second =
        Call(Dispatcher, {{"prefab", "game://prefabs/lamp.prefab.json"}, {"position", {6.0, 0.0, 0.0}}});
    REQUIRE(First.contains("result"));
    REQUIRE(Second.contains("result"));
    const std::string FirstRoot = First["result"]["entity_uuids"][0].get<std::string>();
    const std::string FirstBulb = First["result"]["entity_uuids"][1].get<std::string>();
    core::Uuid SecondBulbUuid;
    REQUIRE(core::Uuid::TryParse(Second["result"]["entity_uuids"][1].get<std::string>(), SecondBulbUuid));
    const auto SecondBulbHeight = [&] {
        const world::EntityId Bulb = WorldRef.FindEntityByUuid(SecondBulbUuid);
        const auto* const Placement = std::as_const(WorldRef).TryGet<world::TransformComponent>(Bulb);
        return Placement != nullptr ? Placement->Position.Y : -1.0;
    };

    Journal.BeginTurn(Engine);
    // The bulb moves up.
    const nlohmann::json Patched = Request(
        "entity_patch",
        {{"uuid", FirstBulb}, {"components", {{"Transform", {{"position", {0.0, 2.0, 0.0}}}}}}}
    );
    REQUIRE(Patched.contains("result"));
    CHECK(Patched["result"]["prefab_instance"]["prefab"] == "game://prefabs/lamp.prefab.json");
    CHECK(Patched["result"]["prefab_instance"]["live_instances"] == 2);
    CHECK(Patched["result"]["prefab_instance"]["root_uuid"] == FirstRoot);
    CHECK(SecondBulbHeight() == 1.0);

    SECTION("the prefab takes the edits, every instance follows, the scene keeps only the root's placement") {
        // The root (an instance) gets a new component that links to its bulb, and moves itself.
        REQUIRE(Request(
                    "entity_patch",
                    {{"uuid", FirstRoot},
                     {"components",
                      {{"Camera", nlohmann::json::object()},
                       {"DepthOfField", {{"focus_target", FirstBulb}}},
                       {"Transform", {{"position", {1.0, 0.0, 0.0}}}}}}}
        ).contains("result"));
        const nlohmann::json Saved = Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}});
        REQUIRE(Journal.EndTurn());
        REQUIRE(Saved.contains("result"));
        REQUIRE(Saved["result"]["prefabs"].size() == 1u);
        CHECK(Saved["result"]["prefabs"][0]["path"] == "game://prefabs/lamp.prefab.json");
        CHECK(Saved["result"]["prefabs"][0]["live_instances"] == 2);

        const nlohmann::json Lamp = ReadJson(LampFile);
        REQUIRE(Lamp["entities"].size() == 2u);
        CHECK(Lamp["entities"][1]["components"]["Transform"]["position"][1] == 2.0);
        // The link to the instance's bulb became the prefab's own bulb uuid.
        CHECK(Lamp["entities"][0]["components"]["DepthOfField"]["focus_target"] == LampBulbUuid);
        CHECK(Lamp["entities"][0]["components"]["Transform"].empty());
        CHECK(SecondBulbHeight() == 2.0);

        const nlohmann::json Scene = ReadJson(GameRoot.Path / "scenes" / "lamps.scene.json");
        REQUIRE(Scene["entities"].size() == 2u);
        for (const nlohmann::json& Entry : Scene["entities"]) {
            CHECK_FALSE(Entry["components"].contains("DepthOfField"));
            if (Entry["uuid"] == FirstRoot) {
                CHECK(Entry["components"]["Transform"]["position"][0] == 1.0);
            }
        }
        CHECK(Engine.GetSceneEdits().IsEmpty() == false);  // saved to a new file: the scene edits stay

        // Undo puts the prefab file back (the scene file is not an undo target).
        const agent::AgentUndoResult Undone = Journal.UndoLastTurn(Engine);
        CHECK(Undone.PrefabFilesRestored == 1u);
        CHECK(ReadJson(LampFile)["entities"][1]["components"]["Transform"]["position"][1] == 1.0);
    }
    SECTION("deleting a part removes it from the prefab and from every instance") {
        REQUIRE(Request("entity_despawn", {{"uuid", FirstBulb}}).contains("result"));
        REQUIRE(Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}}).contains("result"));
        REQUIRE(Journal.EndTurn());
        CHECK(ReadJson(LampFile)["entities"].size() == 1u);
        CHECK_FALSE(WorldRef.FindEntityByUuid(SecondBulbUuid).IsValid());
    }
    SECTION("the instance an entity belongs to") {
        world::PrefabInstanceInfo Info;
        core::Uuid RootUuid;
        REQUIRE(core::Uuid::TryParse(FirstRoot, RootUuid));
        const world::EntityId Root = WorldRef.FindEntityByUuid(RootUuid);
        REQUIRE(world::FindPrefabInstanceOf(WorldRef, Root, Info));
        CHECK(Info.Root == Root);
        CHECK(Info.LiveInstanceCount == 2u);
        // A scene entity attached under an instance is not part of it.
        const world::EntityId Sign = WorldRef.Spawn("Sign");
        WorldRef.AddOrReplace<world::ChildOfComponent>(Sign).Parent = WorldRef.MakeRef(Root);
        CHECK_FALSE(world::FindPrefabInstanceOf(WorldRef, Sign, Info));
        CHECK_FALSE(world::FindPrefabInstanceOf(WorldRef, WorldRef.Spawn("Loose"), Info));
        CHECK_FALSE(world::FindPrefabInstanceOf(WorldRef, world::EntityId{}, Info));
        REQUIRE(Journal.EndTurn());
    }
    SECTION("a prefab file that cannot take the edits refuses the save") {
        // The bulb is gone from the file, the file is broken, the file is gone.
        nlohmann::json NoBulb = MakeLampPrefab();
        NoBulb["entities"].erase(1);
        for (const std::string& Text : {NoBulb.dump(), std::string("{"), std::string()}) {
            if (Text.empty()) {
                std::filesystem::remove(LampFile);
            } else {
                std::ofstream(LampFile) << Text;
            }
            const nlohmann::json Saved = Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}});
            REQUIRE(Saved.contains("error"));
            CHECK(Saved["error"]["message"].get<std::string>().find("lamp.prefab.json") != std::string::npos);
        }
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "scenes" / "lamps.scene.json"));
        REQUIRE(Journal.EndTurn());
    }
    SECTION("a link out of the instance is refused and nothing is written") {
        const world::EntityId Outside = WorldRef.Spawn("Beacon");
        REQUIRE(Request(
                    "entity_patch",
                    {{"uuid", FirstBulb},
                     {"components",
                      {{"Camera", nlohmann::json::object()},
                       {"DepthOfField", {{"focus_target", WorldRef.GetUuid(Outside).ToString()}}}}}}
        ).contains("result"));
        const nlohmann::json Saved = Request("scene_save", {{"path", "game://scenes/lamps.scene.json"}});
        REQUIRE(Journal.EndTurn());
        REQUIRE(Saved.contains("error"));
        CHECK(Saved["error"]["message"].get<std::string>().find("lamp.prefab.json") != std::string::npos);
        CHECK(ReadJson(LampFile) == MakeLampPrefab());
        CHECK_FALSE(std::filesystem::exists(GameRoot.Path / "scenes" / "lamps.scene.json"));
        CHECK(SecondBulbHeight() == 1.0);
    }

    Engine.Shutdown();
}
