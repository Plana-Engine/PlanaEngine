// The one undo history of the person and the agents (agent::UndoStack behind edit_undo / edit_redo).

#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestAllocationCount.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/gameplay/Player.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* PostUuid = "018f3a10-0000-4000-8000-0000000000d1";
constexpr const char* LampUuid = "018f3a10-0000-4000-8000-0000000000d2";
constexpr const char* SparkUuid = "018f3a10-0000-4000-8000-0000000000d3";
constexpr std::string_view ScenePath = "game://scenes/yard.scene.json";

// A scene file with a Post and a Lamp under it, its Runtime and the commands that edit it.
struct YardEditor {
    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory GameRoot{"plana_undo_stack"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::UndoStack& Undo = Commands.GetUndoStack();
    const agent::EditSource Person = agent::EditSource::Person();
    const agent::EditSource Chat = agent::EditSource::Agent("chat");

    YardEditor() {
        std::filesystem::create_directories(GameRoot.Path / "scenes");
        const core::Json Scene{
            {"schema_version", 5},
            {"scene_name", "yard"},
            {"entities",
             {
                 {{"uuid", PostUuid}, {"name", "Post"}, {"components", {{"Transform", core::Json::MakeObject()}}}},
                 {{"uuid", LampUuid},
                  {"name", "Lamp"},
                  {"components",
                   {{"Transform", {{"position", {0.0, 2.0, 0.0}}}},
                    {"PointLight", core::Json::MakeObject()},
                    {"ChildOf", {{"parent", PostUuid}}}}}},
             }},
        };
        std::ofstream(GameRoot.Path / "scenes" / "yard.scene.json") << core::ToCanonicalJsonText(Scene);
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-undo-stack");
        Config.GameContentRootDirectory = GameRoot.Path.string();
        Config.EnableHotReload = false;
        REQUIRE(Engine.Initialize(Config));
        REQUIRE(Engine.LoadScene(ScenePath));
    }
    ~YardEditor() {
        Engine.Shutdown();
    }
    YardEditor(const YardEditor&) = delete;
    YardEditor& operator=(const YardEditor&) = delete;

    core::Json Run(std::string_view Name, const core::Json& Params, const agent::EditSource& Source) {
        core::Result<core::Json> Done = Commands.Invoke(Name, Params, Source);
        INFO(Name << " " << core::ToCompactJsonText(Params) << ": " << (Done ? "" : Done.error().Message));
        REQUIRE(Done.has_value());
        return *std::move(Done);
    }
    std::string RefusalOf(std::string_view Name, const core::Json& Params, const agent::EditSource& Source) {
        const core::Result<core::Json> Done = Commands.Invoke(Name, Params, Source);
        REQUIRE_FALSE(Done.has_value());
        return Done.error().Message;
    }
    void Move(const char* Uuid, double X, const agent::EditSource& Source) {
        Run("entity_patch", {{"uuid", Uuid}, {"components", {{"Transform", {{"position", {X, 0.0, 0.0}}}}}}}, Source);
    }
    [[nodiscard]] double GetX(const char* Uuid) {
        const core::Uuid Id = test::ValueOf(core::Uuid::Parse(Uuid));
        const world::World& World = Engine.GetWorld();
        return World.Get<world::TransformComponent>(World.FindEntityByUuid(Id)).Position.X;
    }
    // Everything an edit can change: the saved fields of every entity by uuid, the unsaved scene edits and the tuning.
    [[nodiscard]] core::Json Capture() const {
        const world::World& World = Engine.GetWorld();
        core::Json Entities = core::Json::MakeObject();
        for (const world::EntityId Entity : World.GetAliveEntitiesSorted()) {
            Entities[World.GetUuid(Entity).ToString()] = World.SerializeEntity(Entity, core::FieldFilter::Saved);
        }
        return {
            {"entities", std::move(Entities)},
            {"scene_edits", Engine.GetSceneEdits().ToJson()},
            {"spring_bone", World.TuningToJson("spring_bone", core::FieldFilter::Saved)},
        };
    }
};

}  // namespace

TEST_CASE("Edits of the person and an AI undo newest first, one step each, and redo in order", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 1.0, Yard.Person);
    const u64 Reply = Yard.Undo.BeginGroup(Yard.Chat);
    Yard.Move(PostUuid, 2.0, Yard.Chat);
    Yard.Run("entity_spawn", {{"name", "Fence"}}, Yard.Chat);
    Yard.Undo.EndGroup(Yard.Chat);
    Yard.Move(PostUuid, 3.0, Yard.Person);
    REQUIRE(Yard.Undo.GetSteps().size() == 3u);
    CHECK(Yard.Undo.GetSteps()[1].GetGroup() == Reply);
    CHECK(Yard.Undo.GetSteps()[1].GetSource() == Yard.Chat);

    // An AI never takes back the person's edit.
    CHECK(Yard.RefusalOf("edit_undo", core::Json::MakeObject(), Yard.Chat).contains("not yours"));
    CHECK(Yard.GetX(PostUuid) == 3.0);

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK_FALSE(Yard.Engine.GetWorld().FindEntityByName("Fence").IsValid());
    CHECK_FALSE(Yard.Undo.HasStepOf(Reply));
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 0.0);
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    CHECK(Yard.RefusalOf("edit_undo", core::Json::MakeObject(), Yard.Person).contains("nothing to undo"));

    Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    CHECK(Yard.Engine.GetWorld().FindEntityByName("Fence").IsValid());
    CHECK(Yard.Undo.HasStepOf(Reply));

    Yard.Move(PostUuid, 9.0, Yard.Chat);  // a new edit: the person's third move cannot be redone any more
    CHECK(Yard.RefusalOf("edit_redo", core::Json::MakeObject(), Yard.Person).contains("nothing to redo"));
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Chat);
    CHECK(Yard.GetX(PostUuid) == 2.0);
}

TEST_CASE("edit_history lists who changed what and edit_revert takes back one older step", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(LampUuid, 5.0, Yard.Chat);
    Yard.Move(PostUuid, 2.0, Yard.Person);

    const core::Json History = Yard.Run("edit_history", core::Json::MakeObject(), Yard.Person);
    REQUIRE(History["steps"].Size() == 3u);
    const core::Json& ChatStep = History["steps"][1];  // newest first
    CHECK(ChatStep["step"].AsU64() == 1u);
    CHECK(ChatStep.StringOr("by") == "agent");
    CHECK(ChatStep.StringOr("session") == "chat");
    REQUIRE(ChatStep["changes"].Size() == 1u);
    const core::Json& Moved = ChatStep["changes"][0];
    CHECK(Moved.StringOr("target") == "Lamp");
    CHECK(Moved.StringOr("what") == "Transform.position");
    CHECK(Moved.StringOr("before") == core::ToCompactJsonText(core::Json{0.0, 2.0, 0.0}));
    CHECK(Moved.StringOr("now") == core::ToCompactJsonText(core::Json{5.0, 0.0, 0.0}));
    CHECK(History["steps"][0].StringOr("by") == "person");

    // An AI reverts only its own steps; the person reverts any. The newer moves of the Post stay.
    CHECK(Yard.RefusalOf("edit_revert", {{"step", 0}}, Yard.Chat).contains("not yours"));
    Yard.Run("edit_revert", {{"step", 1}}, Yard.Person);
    CHECK(Yard.GetX(LampUuid) == 0.0);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    REQUIRE(Yard.Undo.GetSteps().size() == 4u);
    CHECK(Yard.Undo.GetSteps().back().GetSource() == Yard.Person);

    // The revert is an edit of its own: undo brings the AI's move back.
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(LampUuid) == 5.0);
    CHECK(Yard.RefusalOf("edit_revert", {{"step", 7}}, Yard.Person).contains("no step 7"));
}

TEST_CASE("Taking back an older step keeps the newer edits unsaved, so saving writes them", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(LampUuid, 5.0, Yard.Person);
    Yard.Move(PostUuid, 2.0, Yard.Person);
    Yard.Run("edit_revert", {{"step", 0}}, Yard.Person);

    Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.GetX(PostUuid) == 2.0);
    CHECK(Yard.GetX(LampUuid) == 0.0);
}

TEST_CASE("Taking back an older tuning step keeps the newer values of other fields", "[agent][undo]") {
    YardEditor Yard;
    const auto Patch = [&Yard](const char* Field, double Value) {
        Yard.Run("tuning_patch", {{"domain", "spring_bone"}, {"patch", {{Field, Value}}}}, Yard.Person);
    };
    const auto Read = [&Yard](const char* Field) {
        return Yard.Engine.GetWorld().TuningToJson("spring_bone", core::FieldFilter::Saved)[Field];
    };
    const core::Json ReferenceRateBefore = Read("reference_rate_hz");
    Patch("reference_rate_hz", 77.0);
    Patch("max_tail_speed_mps", 99.0);

    const core::Json History = Yard.Run("edit_history", core::Json::MakeObject(), Yard.Person);
    const core::Json& Listed = History["steps"][1]["changes"][0];
    CHECK(Listed["target"] == "tuning spring_bone");
    CHECK(Listed["what"] == "reference_rate_hz");
    CHECK(Listed["before"] == core::ToCompactJsonText(ReferenceRateBefore));

    Yard.Run("edit_revert", {{"step", 0}}, Yard.Person);
    CHECK(Read("reference_rate_hz") == ReferenceRateBefore);
    CHECK(Read("max_tail_speed_mps") == 99.0);
}

TEST_CASE("An edit the person makes during an AI reply stays between the reply's steps", "[agent][undo]") {
    YardEditor Yard;
    const u64 Reply = Yard.Undo.BeginGroup(Yard.Chat);
    Yard.Move(PostUuid, 1.0, Yard.Chat);
    Yard.Move(PostUuid, 2.0, Yard.Chat);
    Yard.Move(LampUuid, 5.0, Yard.Person);
    Yard.Move(PostUuid, 3.0, Yard.Chat);
    Yard.Undo.EndGroup(Yard.Chat);

    REQUIRE(Yard.Undo.GetSteps().size() == 3u);
    CHECK(Yard.Undo.GetSteps()[0].GetGroup() == Reply);
    CHECK(Yard.Undo.GetSteps()[1].GetSource() == Yard.Person);
    CHECK(Yard.Undo.GetSteps()[2].GetGroup() == Reply);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    CHECK(Yard.GetX(LampUuid) == 5.0);
}

TEST_CASE("Undo and redo answer with whose edit it was, what changed and what came back", "[agent][undo]") {
    YardEditor Yard;
    Yard.Run("entity_despawn", {{"uuid", PostUuid}}, Yard.Chat);
    const core::Json Undone = Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Undone["by"] == "agent");
    CHECK_FALSE(Undone["changes"].IsEmpty());
    CHECK(Undone["revived_uuids"].Size() == 2u);

    const core::Json Redone = Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    CHECK(Redone["revived_uuids"].IsEmpty());

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    Yard.Move(PostUuid, 4.0, Yard.Chat);
    CHECK(Yard.RefusalOf("edit_redo", core::Json::MakeObject(), Yard.Person).contains("the AI made a new edit"));
}

TEST_CASE("A patch that changes nothing makes no undo step and no blank name is taken", "[agent][undo]") {
    YardEditor Yard;
    Yard.Run("entity_patch", {{"uuid", PostUuid}, {"set_name", " Post "}}, Yard.Person);
    CHECK(Yard.Undo.GetSteps().empty());
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    CHECK(Yard.RefusalOf("entity_patch", {{"uuid", PostUuid}, {"set_name", "  "}}, Yard.Person).contains("blank"));
}

TEST_CASE("An entity of the scene does not go under one that the game made", "[agent][undo]") {
    YardEditor Yard;
    const world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Player = World.Find<gameplay::PlayerComponent>();
    REQUIRE(World.IsSpawnedAtRuntime(Player));
    const core::Json Attach{
        {"uuid", PostUuid},
        {"components", {{"ChildOf", {{"parent", World.GetUuid(Player).ToString()}}}}},
    };
    CHECK(Yard.RefusalOf("entity_patch", Attach, Yard.Person).contains("the game made that parent"));
}

TEST_CASE("Undoing every kind of edit and redoing it gives the same world both ways", "[agent][undo]") {
    YardEditor Yard;
    std::vector<core::Json> States{Yard.Capture()};
    const auto Edit = [&](std::string_view Name, const core::Json& Params) {
        Yard.Run(Name, Params, Yard.Person);
        States.push_back(Yard.Capture());
        CHECK(States.back() != States[States.size() - 2u]);
    };
    Edit("entity_patch", {{"uuid", PostUuid}, {"set_name", "Gate"}, {"components", {{"Tag", {{"tag", "wood"}}}}}});
    Edit("entity_patch", {{"uuid", LampUuid}, {"remove_components", {"PointLight"}}});
    Edit("entity_patch", {{"uuid", LampUuid}, {"components", {{"PointLight", {{"range_m", 4.0}}}}}});
    Edit("entity_spawn", {{"name", "Fence"}, {"components", {{"Transform", {{"position", {1.0, 2.0, 3.0}}}}}}});
    Edit("tuning_patch", {{"domain", "spring_bone"}, {"patch", {{"reference_rate_hz", 77.0}}}});
    Edit("entity_despawn", {{"uuid", PostUuid}});  // with its Lamp

    for (u32 Round = 0; Round < 2; ++Round) {
        for (usize Index = States.size() - 1u; Index-- > 0u;) {
            INFO("undo to state " << Index);
            CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["problems"].IsEmpty());
            CHECK(Yard.Capture() == States[Index]);
        }
        for (usize Index = 1; Index < States.size(); ++Index) {
            INFO("redo to state " << Index);
            CHECK(Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person)["problems"].IsEmpty());
            CHECK(Yard.Capture() == States[Index]);
        }
    }
}

TEST_CASE("edit_undo names each kind of thing it put back, and only those", "[agent][undo]") {
    YardEditor Yard;
    const auto UndoSummary = [&Yard] {
        return Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["summary"];
    };
    Yard.Move(PostUuid, 1.0, Yard.Person);
    CHECK(UndoSummary() == "1 entities put back");
    Yard.Run("entity_spawn", {{"name", "Fence"}}, Yard.Person);
    CHECK(UndoSummary() == "1 spawned entities removed");
    const core::Json Tuning{{"domain", "spring_bone"}, {"patch", {{"reference_rate_hz", 77.0}}}};
    Yard.Run("tuning_patch", Tuning, Yard.Person);
    CHECK(UndoSummary() == "tuning 'spring_bone.reference_rate_hz' restored");

    // One step of several kinds lists them all.
    Yard.Undo.BeginGroup(Yard.Person);
    Yard.Run("tuning_patch", Tuning, Yard.Person);
    Yard.Run("prefab_create", {{"uuid", LampUuid}, {"path", "game://prefabs/lamp.prefab.json"}}, Yard.Person);
    Yard.Undo.EndGroup(Yard.Person);
    CHECK(
        UndoSummary() == "1 entities put back; tuning 'spring_bone.reference_rate_hz' restored; 1 prefab files restored"
    );
}

TEST_CASE("An AI cannot edit an entity while the person drags one of its values", "[agent][undo]") {
    YardEditor Yard;
    Yard.Undo.BeginGroup(Yard.Person, {std::string(LampUuid), "spring_bone"});
    Yard.Move(LampUuid, 1.0, Yard.Person);
    Yard.Move(LampUuid, 2.0, Yard.Person);

    const core::Json Patch{{"uuid", LampUuid}, {"set_name", "Mine"}};
    CHECK(Yard.RefusalOf("entity_patch", Patch, Yard.Chat).contains("dragging"));
    CHECK(Yard.RefusalOf("entity_despawn", {{"uuid", PostUuid}}, Yard.Chat).contains("dragging"));
    CHECK(Yard.RefusalOf("prefab_create", {{"uuid", PostUuid}, {"path", "game://prefabs/a.prefab.json"}}, Yard.Chat)
              .contains("dragging"));
    CHECK(Yard.RefusalOf("tuning_patch", {{"domain", "spring_bone"}, {"patch", {{"enabled", false}}}}, Yard.Chat)
              .contains("dragging"));
    CHECK(Yard.RefusalOf("edit_undo", core::Json::MakeObject(), Yard.Chat).contains("not yours"));
    REQUIRE(Yard.Undo.GetSteps().size() == 1u);  // the drag; a refused command leaves no step
    Yard.Move(PostUuid, 4.0, Yard.Chat);  // another entity is free

    Yard.Undo.EndGroup(Yard.Person);
    Yard.Run("entity_patch", Patch, Yard.Chat);
}

TEST_CASE("Undoing an edit after it was saved is an unsaved change again", "[agent][undo][scene]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(PostUuid, 2.0, Yard.Person);
    Yard.Run("entity_despawn", {{"uuid", LampUuid}}, Yard.Person);
    Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.GetSceneEdits().IsEmpty());
    REQUIRE(Yard.Undo.GetSteps().size() == 3u);  // saving is not an edit

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK_FALSE(Yard.Engine.GetSceneEdits().IsEmpty());
    Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK(Yard.Engine.GetWorld().FindEntityByName("Lamp").IsValid());
}

TEST_CASE("A failed edit leaves no undo step and a loaded scene drops the old scene's", "[agent][undo]") {
    YardEditor Yard;
    Yard.RefusalOf("tuning_patch", {{"domain", "spring_bone"}, {"patch", {{"no_such", 1}}}}, Yard.Person);
    Yard.RefusalOf("entity_patch", {{"uuid", PostUuid}, {"components", {{"NoSuch", 1}}}}, Yard.Person);
    CHECK(Yard.Undo.GetSteps().empty());

    const core::Json Before = Yard.Engine.GetWorld().TuningToJson("spring_bone", core::FieldFilter::Saved);
    Yard.Run("tuning_patch", {{"domain", "spring_bone"}, {"patch", {{"reference_rate_hz", 77.0}}}}, Yard.Person);
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(PostUuid, 2.0, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["problems"].Size() == 1u);
    CHECK(Yard.Undo.GetSteps().size() == 1u);
    CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["problems"].IsEmpty());
    CHECK(Yard.Engine.GetWorld().TuningToJson("spring_bone", core::FieldFilter::Saved) == Before);
}

TEST_CASE("entity_duplicate copies a subtree and undo takes it back whole", "[agent][undo]") {
    YardEditor Yard;
    const core::Json Before = Yard.Capture();
    const core::Json Copy = Yard.Run("entity_duplicate", {{"uuid", PostUuid}}, Yard.Person);
    REQUIRE(Copy["entity_uuids"].Size() == 2u);
    const std::string* const RootText = Copy["entity_uuids"].Element(0)->AsString();
    const std::string* const LampText = Copy["entity_uuids"].Element(1)->AsString();
    REQUIRE(RootText != nullptr);
    REQUIRE(LampText != nullptr);
    CHECK(*RootText != PostUuid);
    const core::Uuid LampId = test::ValueOf(core::Uuid::Parse(*LampText));
    const world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Lamp = World.FindEntityByUuid(LampId);
    REQUIRE(World.IsAlive(Lamp));
    CHECK(World.Get<world::ChildOfComponent>(Lamp).Parent.Id.ToString() == *RootText);
    CHECK(World.Has<world::PointLightComponent>(Lamp));

    const core::Json After = Yard.Capture();
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == Before);
    Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == After);

    Yard.Run("scene_save", core::Json::MakeObject(), Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(World.IsAlive(World.FindEntityByUuid(LampId)));
}

TEST_CASE("Entities duplicated together link to each other's copies", "[agent][undo]") {
    YardEditor Yard;
    const core::Json Watcher = Yard.Run(
        "entity_spawn",
        {{"name", "Watcher"}, {"components", {{"Transform", core::Json::MakeObject()}}}},
        Yard.Person
    );
    const std::string WatcherUuid = Watcher.StringOr("uuid");
    Yard.Run(
        "entity_patch",
        {{"uuid", WatcherUuid},
         {"components", {{"Camera", core::Json::MakeObject()}, {"DepthOfField", {{"focus_target", PostUuid}}}}}},
        Yard.Person
    );
    const core::Json Before = Yard.Capture();
    const core::Json Copied =
        Yard.Run("entity_duplicate", {{"uuid", WatcherUuid}, {"with_uuids", {PostUuid}}}, Yard.Person);
    REQUIRE(Copied["root_uuids"].Size() == 2u);
    CHECK(Copied["entity_uuids"].Size() == 3u);
    CHECK(Copied["components"]["DepthOfField"]["focus_target"]["uuid"] == Copied["root_uuids"][1]);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == Before);

    CHECK(Yard.RefusalOf("entity_duplicate", {{"uuid", PostUuid}, {"with_uuids", {LampUuid}}}, Yard.Person)
              .contains("under another"));
}

TEST_CASE("keep_world_transform leaves an entity in place under a new parent and without one", "[agent][undo]") {
    YardEditor Yard;
    Yard.Run(
        "entity_patch",
        {{"uuid", PostUuid},
         {"components",
          {{"Transform", {{"position", {5.0, 0.0, 0.0}}, {"rotation", {0.0, 90.0, 0.0}}, {"scale", {2, 2, 2}}}}}}},
        Yard.Person
    );
    const world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Lamp = World.FindEntityByUuid(test::ValueOf(core::Uuid::Parse(LampUuid)));
    const auto GlobalPlace = [&] {
        return World.Get<world::GlobalTransformComponent>(Lamp);
    };
    const world::GlobalTransformComponent Start = GlobalPlace();
    const auto CheckInPlace = [&] {
        const world::GlobalTransformComponent Now = GlobalPlace();
        CHECK(glm::length(Now.Position.OffsetFrom(Start.Position)) < 1e-4);
        CHECK(std::abs(glm::dot(Now.Rotation, Start.Rotation)) > 0.9999f);
        CHECK(glm::length(Now.Scale - Start.Scale) < 1e-4f);
    };
    Yard.Run(
        "entity_patch",
        {{"uuid", LampUuid}, {"remove_components", {"ChildOf"}}, {"keep_world_transform", true}},
        Yard.Person
    );
    CHECK_FALSE(World.Has<world::ChildOfComponent>(Lamp));
    CheckInPlace();
    Yard.Run(
        "entity_patch",
        {{"uuid", LampUuid}, {"components", {{"ChildOf", {{"parent", PostUuid}}}}}, {"keep_world_transform", true}},
        Yard.Person
    );
    CHECK(World.Has<world::ChildOfComponent>(Lamp));
    CheckInPlace();
}

TEST_CASE("An edit cannot mark an entity as made by the game", "[agent]") {
    YardEditor Yard;
    const core::Json Mark{{"uuid", PostUuid}, {"components", {{"RuntimeSpawned", core::Json::MakeObject()}}}};
    CHECK(Yard.RefusalOf("entity_patch", Mark, Yard.Person).contains("RuntimeSpawned"));
    Yard.Move(PostUuid, 2.0, Yard.Person);
    CHECK_FALSE(Yard.Engine.GetSceneEdits().IsEmpty());
}

TEST_CASE("sim_set_paused holds the simulation, and commands refuse unknown targets", "[agent]") {
    YardEditor Yard;
    Yard.Run("sim_set_paused", {{"paused", true}}, Yard.Chat);
    CHECK(Yard.Engine.IsSimulationPaused());
    REQUIRE(Yard.Engine.StepFrames(3) == 3);
    const world::World& World = Yard.Engine.GetWorld();
    CHECK(World.TryGetResource<world::FixedTime>()->IsPaused());
    Yard.Run("sim_set_paused", {{"paused", false}}, Yard.Chat);
    REQUIRE(Yard.Engine.StepFrames(1) == 1);
    CHECK_FALSE(World.TryGetResource<world::FixedTime>()->IsPaused());

    CHECK(Yard.RefusalOf("tuning_save", {{"domain", "no_such"}}, Yard.Chat).contains("no_such"));
    CHECK(
        Yard.RefusalOf("entity_duplicate", {{"uuid", "018f3a10-0000-4000-8000-0000000000ff"}}, Yard.Chat).size() > 0u
    );
}

TEST_CASE("Taking an entity off its parent moves its world pose in the same edit", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 5.0, Yard.Person);
    const core::Uuid Lamp = test::ValueOf(core::Uuid::Parse(LampUuid));
    const world::World& World = Yard.Engine.GetWorld();
    const auto GlobalX = [&] {
        return World.Get<world::GlobalTransformComponent>(World.FindEntityByUuid(Lamp)).Position.X;
    };
    REQUIRE(GlobalX() == 5.0);

    Yard.Run("entity_patch", {{"uuid", LampUuid}, {"remove_components", {"ChildOf"}}}, Yard.Person);
    CHECK(GlobalX() == 0.0);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(GlobalX() == 5.0);
}

TEST_CASE("scene_changes lists each unsaved change and who made it", "[agent][undo][scene_changes]") {
    YardEditor Yard;
    CHECK(Yard.Run("scene_changes", core::Json::MakeObject(), Yard.Person)["entities"].IsEmpty());
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Run("entity_patch", {{"uuid", PostUuid}, {"set_name", "Pole"}}, Yard.Chat);
    Yard.Run("entity_despawn", {{"uuid", LampUuid}}, Yard.Person);
    const core::Json Fence = Yard.Run("entity_spawn", {{"name", "Fence"}}, Yard.Chat);

    const core::Json Listed = Yard.Run("scene_changes", core::Json::MakeObject(), Yard.Chat);
    CHECK(Listed["scene_path"] == ScenePath);
    std::map<std::string, core::Json> ByName;
    for (const core::Json& Entity : Listed["entities"].Elements()) {
        ByName.emplace(Entity.StringOr("name"), Entity);
    }
    REQUIRE(ByName.size() == 3u);
    CHECK(ByName.at("Pole")["state"] == "changed");
    CHECK(
        ByName.at("Pole")["changes"] ==
        core::Json{
            {{"what", "name"}, {"by", "agent"}},
            {{"what", "Transform.position"}, {"by", "person"}, {"in_file", "[0.0,0.0,0.0]"}, {"now", "[1.0,0.0,0.0]"}}
        }
    );
    CHECK(ByName.at("Lamp")["state"] == "deleted");
    CHECK(ByName.at("Lamp")["changes"][0]["by"] == "person");
    CHECK(ByName.at("Fence")["state"] == "new");
    CHECK(ByName.at("Fence")["changes"][0]["by"] == "agent");
}

TEST_CASE("scene_save with uuids saves only those entities and what the file needs with them", "[agent][undo]") {
    YardEditor Yard;
    const auto Saved = [&Yard] {
        std::map<std::string, core::Json> Entries;
        const core::Json File = test::ReadJsonFile(Yard.GameRoot.Path / "scenes" / "yard.scene.json");
        for (const core::Json& Entry : File["entities"].Elements()) {
            Entries.emplace(Entry.StringOr("name"), Entry);
        }
        return Entries;
    };
    SECTION("the other changes stay unsaved") {
        Yard.Move(PostUuid, 1.0, Yard.Person);
        Yard.Move(LampUuid, 2.0, Yard.Person);
        Yard.Run("scene_save", {{"uuids", {PostUuid}}}, Yard.Person);
        CHECK(Saved().at("Post")["components"]["Transform"]["position"] == core::Json{1.0, 0.0, 0.0});
        CHECK(Saved().at("Lamp")["components"]["Transform"]["position"] == core::Json{0.0, 2.0, 0.0});
        const core::Json Left = Yard.Run("scene_changes", core::Json::MakeObject(), Yard.Person);
        REQUIRE(Left["entities"].Size() == 1u);
        CHECK(Left["entities"][0]["uuid"] == LampUuid);
        CHECK(Yard.GetX(LampUuid) == 2.0);

        // Undoing the saved change makes it an unsaved one again and leaves the lamp's alone.
        Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
        Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
        CHECK(Yard.GetX(PostUuid) == 0.0);
        Yard.Run("scene_save", core::Json::MakeObject(), Yard.Person);
        // A field at its default is left out of the file.
        CHECK_FALSE(Saved().at("Post")["components"]["Transform"].Contains("position"));
    }
    SECTION("a new entity takes the new entity it is under") {
        const core::Json Fence = Yard.Run("entity_spawn", {{"name", "Fence"}}, Yard.Person);
        const core::Json Hinge = Yard.Run(
            "entity_spawn",
            {{"name", "Hinge"}, {"components", {{"ChildOf", {{"parent", Fence["uuid"]}}}}}},
            Yard.Person
        );
        const core::Json Gate = Yard.Run("entity_spawn", {{"name", "Gate"}}, Yard.Person);
        const core::Json Done = Yard.Run("scene_save", {{"uuids", {Hinge["uuid"]}}}, Yard.Person);
        CHECK(Done["edited_entities"] == 2u);
        CHECK(Saved().contains("Fence"));
        CHECK(Saved().contains("Hinge"));
        CHECK_FALSE(Saved().contains("Gate"));
    }
    SECTION("a deleted entity takes what was deleted under it") {
        Yard.Run("entity_despawn", {{"uuid", PostUuid}}, Yard.Person);
        Yard.Run("scene_save", {{"uuids", {PostUuid}}}, Yard.Person);
        CHECK(Saved().empty());
        CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    }
    SECTION("an entity without a change, and uuids with a path, are refused") {
        CHECK(Yard.RefusalOf("scene_save", {{"uuids", {PostUuid}}}, Yard.Person).contains("scene_changes"));
        Yard.Move(PostUuid, 1.0, Yard.Person);
        CHECK(Yard.RefusalOf("scene_save", {{"uuids", {PostUuid}}, {"path", ScenePath}}, Yard.Person)
                  .contains("leave out"));
    }
}

TEST_CASE(
    "scene_discard puts entities back as the scene file has them, and undo brings the change back",
    "[agent][undo]"
) {
    YardEditor Yard;
    const core::Json AsInFile = Yard.Capture();
    const char* Picked = nullptr;
    SECTION("changed, added and removed fields and the name") {
        Yard.Move(LampUuid, 4.0, Yard.Chat);
        Yard.Run(
            "entity_patch",
            {{"uuid", LampUuid},
             {"set_name", "Lantern"},
             {"components", {{"Tag", {{"tag", "light"}}}}},
             {"remove_components", {"PointLight"}}},
            Yard.Chat
        );
        Picked = LampUuid;
    }
    SECTION("a deleted parent returns with its children") {
        Yard.Run("entity_despawn", {{"uuid", PostUuid}}, Yard.Person);
        Picked = PostUuid;
    }
    SECTION("a deleted child returns with its parent") {
        Yard.Run("entity_despawn", {{"uuid", PostUuid}}, Yard.Person);
        Picked = LampUuid;
    }
    SECTION("a file entity moved under a new one goes back to its own parent") {
        constexpr const char* FenceUuid = "018f3a10-0000-4000-8000-0000000000d3";
        Yard.Run("entity_spawn", {{"name", "Fence"}, {"uuid", FenceUuid}}, Yard.Person);
        Yard.Run(
            "entity_patch",
            {{"uuid", LampUuid}, {"components", {{"ChildOf", {{"parent", FenceUuid}}}}}},
            Yard.Person
        );
        Picked = FenceUuid;
    }
    const core::Json Edited = Yard.Capture();
    REQUIRE(Picked != nullptr);
    Yard.Run("scene_discard", {{"uuids", {Picked}}}, Yard.Person);
    CHECK(Yard.Capture() == AsInFile);
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == Edited);
}

TEST_CASE("Discarding one entity keeps the changes of the others", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(LampUuid, 2.0, Yard.Person);
    Yard.Run("scene_discard", {{"uuids", {PostUuid}}}, Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 0.0);
    CHECK(Yard.GetX(LampUuid) == 2.0);
    CHECK(Yard.Engine.GetSceneEdits().GetEntityCount() == 1u);
}

TEST_CASE("Undoing the removal of a game-spawned entity leaves nothing for the scene file", "[agent][undo]") {
    YardEditor Yard;
    world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Spark = World.SpawnWithUuid("Spark", test::ValueOf(core::Uuid::Parse(SparkUuid)));
    World.AddOrReplace<world::RuntimeSpawnedComponent>(Spark);
    const core::Json Before = Yard.Capture();

    Yard.Run("entity_despawn", {{"uuid", SparkUuid}}, Yard.Person);
    CHECK_FALSE(World.IsAlive(Spark));
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    const world::EntityId Restored = World.FindEntityByUuid(test::ValueOf(core::Uuid::Parse(SparkUuid)));
    REQUIRE(Restored.IsValid());
    CHECK(World.IsSpawnedAtRuntime(Restored));
    CHECK(Yard.Capture() == Before);
}

TEST_CASE("Taking back a replaced parent also forgets its new child, so a save does not write it", "[agent][undo]") {
    YardEditor Yard;
    const core::Json Transform{{"Transform", core::Json::MakeObject()}};
    core::Json UnderPost = Transform;
    UnderPost["ChildOf"] = {{"parent", PostUuid}};
    Yard.Undo.BeginGroup(Yard.Chat);
    Yard.Run("entity_despawn", {{"uuid", PostUuid}}, Yard.Chat);
    Yard.Run("entity_spawn", {{"uuid", PostUuid}, {"name", "Post"}, {"components", Transform}}, Yard.Chat);
    Yard.Run("entity_spawn", {{"uuid", SparkUuid}, {"name", "Spark"}, {"components", UnderPost}}, Yard.Chat);
    Yard.Undo.EndGroup(Yard.Chat);

    Yard.Run("edit_revert", {{"step", 0}}, Yard.Chat);
    Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Chat);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.Engine.GetWorld().FindEntityByName("Lamp").IsValid());
    CHECK_FALSE(Yard.Engine.GetWorld().FindEntityByName("Spark").IsValid());
}

TEST_CASE("Undoing the spawn of a saved entity that the game removed takes it out of the scene file", "[agent][undo]") {
    YardEditor Yard;
    Yard.Run("entity_spawn", {{"name", "Key"}}, Yard.Person);
    Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Person);
    world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Key = World.FindEntityByName("Key");
    REQUIRE(World.IsAlive(Key));
    World.Despawn(Key);

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(World.FindEntityByName("Post").IsValid());
    CHECK_FALSE(World.FindEntityByName("Key").IsValid());
}

TEST_CASE("Undoing a reply that moved an entity under a new parent keeps that entity", "[agent][undo]") {
    constexpr const char* FenceUuid = "018f3a10-0000-4000-8000-0000000000d5";
    YardEditor Yard;
    const core::Json Before = Yard.Capture();
    Yard.Undo.BeginGroup(Yard.Chat);
    Yard.Move(LampUuid, 5.0, Yard.Chat);
    Yard.Run("entity_spawn", {{"uuid", FenceUuid}, {"name", "Fence"}}, Yard.Chat);
    Yard.Run("entity_patch", {{"uuid", LampUuid}, {"components", {{"ChildOf", {{"parent", FenceUuid}}}}}}, Yard.Chat);
    Yard.Undo.EndGroup(Yard.Chat);

    CHECK(Yard.Undo.Undo(Yard.Engine).Problems.empty());
    CHECK(Yard.Capture() == Before);
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
}

TEST_CASE("Taking back an older spawn tells about the newer children that go with it", "[agent][undo]") {
    constexpr const char* FenceUuid = "018f3a10-0000-4000-8000-0000000000d5";
    constexpr const char* SignUuid = "018f3a10-0000-4000-8000-0000000000d6";
    YardEditor Yard;
    Yard.Run("entity_spawn", {{"uuid", FenceUuid}, {"name", "Fence"}}, Yard.Person);
    Yard.Run(
        "entity_spawn",
        {{"uuid", SignUuid}, {"name", "Sign"}, {"components", {{"ChildOf", {{"parent", FenceUuid}}}}}},
        Yard.Person
    );
    CHECK_FALSE(Yard.Run("edit_revert", {{"step", 0}}, Yard.Person)["problems"].IsEmpty());
    CHECK_FALSE(Yard.Capture()["entities"].Contains(SignUuid));

    // A sign without its fence would make the saved scene unreadable.
    Yard.Run("scene_save", core::Json::MakeObject(), Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK_FALSE(Yard.Capture()["entities"].Contains(SignUuid));
    CHECK(Yard.Capture()["entities"].Contains(LampUuid));
}

TEST_CASE("An edit costs the same however many unsaved edits there are", "[agent][undo]") {
#if PLANA_TEST_COUNTS_ALLOCATIONS
    YardEditor Editor;
    const auto CountMoveAllocations = [&Editor](double X) {
        const u64 Before = test::GetAllocationCount();
        Editor.Move(PostUuid, X, Editor.Person);
        return test::GetAllocationCount() - Before;
    };
    Editor.Move(PostUuid, 1.0, Editor.Person);
    const u64 First = CountMoveAllocations(2.0);
    for (u32 Index = 0; Index < 300; ++Index) {
        Editor.Run("entity_spawn", {{"name", std::format("Crate{}", Index)}}, Editor.Chat);
    }
    const u64 Last = CountMoveAllocations(3.0);
    CAPTURE(First, Last);
    CHECK(Last < First + 300);
#else
    SKIP("Allocations are not counted in sanitizer and MSVC debug builds");
#endif
}
