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
            {"SchemaVersion", 5},
            {"SceneName", "yard"},
            {"Entities",
             {
                 {{"Uuid", PostUuid}, {"Name", "Post"}, {"Components", {{"Transform", core::Json::MakeObject()}}}},
                 {{"Uuid", LampUuid},
                  {"Name", "Lamp"},
                  {"Components",
                   {{"Transform", {{"Position", {0.0, 2.0, 0.0}}}},
                    {"PointLight", core::Json::MakeObject()},
                    {"ChildOf", {{"Parent", PostUuid}}}}}},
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
        Run("entity_patch", {{"Uuid", Uuid}, {"Components", {{"Transform", {{"Position", {X, 0.0, 0.0}}}}}}}, Source);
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
            {"Entities", std::move(Entities)},
            {"SceneEdits", Engine.GetSceneEdits().ToJson()},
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
    Yard.Run("entity_spawn", {{"Name", "Fence"}}, Yard.Chat);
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
    REQUIRE(History["Steps"].Size() == 3u);
    const core::Json& ChatStep = History["Steps"][1];  // newest first
    CHECK(ChatStep["Step"].AsU64() == 1u);
    CHECK(ChatStep.StringOr("By") == "agent");
    CHECK(ChatStep.StringOr("Session") == "chat");
    REQUIRE(ChatStep["Changes"].Size() == 1u);
    const core::Json& Moved = ChatStep["Changes"][0];
    CHECK(Moved.StringOr("Target") == "Lamp");
    CHECK(Moved.StringOr("What") == "Transform.Position");
    CHECK(Moved.StringOr("Before") == core::ToCompactJsonText(core::Json{0.0, 2.0, 0.0}));
    CHECK(Moved.StringOr("Now") == core::ToCompactJsonText(core::Json{5.0, 0.0, 0.0}));
    CHECK(History["Steps"][0].StringOr("By") == "person");

    // An AI reverts only its own steps; the person reverts any. The newer moves of the Post stay.
    CHECK(Yard.RefusalOf("edit_revert", {{"Step", 0}}, Yard.Chat).contains("not yours"));
    Yard.Run("edit_revert", {{"Step", 1}}, Yard.Person);
    CHECK(Yard.GetX(LampUuid) == 0.0);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    REQUIRE(Yard.Undo.GetSteps().size() == 4u);
    CHECK(Yard.Undo.GetSteps().back().GetSource() == Yard.Person);

    // The revert is an edit of its own: undo brings the AI's move back.
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(LampUuid) == 5.0);
    CHECK(Yard.RefusalOf("edit_revert", {{"Step", 7}}, Yard.Person).contains("no step 7"));
}

TEST_CASE("Taking back an older step keeps the newer edits unsaved, so saving writes them", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(LampUuid, 5.0, Yard.Person);
    Yard.Move(PostUuid, 2.0, Yard.Person);
    Yard.Run("edit_revert", {{"Step", 0}}, Yard.Person);

    Yard.Run("scene_save", {{"Path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.GetX(PostUuid) == 2.0);
    CHECK(Yard.GetX(LampUuid) == 0.0);
}

TEST_CASE("Taking back an older tuning step keeps the newer values of other fields", "[agent][undo]") {
    YardEditor Yard;
    const auto Patch = [&Yard](const char* Field, double Value) {
        Yard.Run("tuning_patch", {{"Domain", "spring_bone"}, {"Patch", {{Field, Value}}}}, Yard.Person);
    };
    const auto Read = [&Yard](const char* Field) {
        return Yard.Engine.GetWorld().TuningToJson("spring_bone", core::FieldFilter::Saved)[Field];
    };
    const core::Json ReferenceRateBefore = Read("ReferenceRateHz");
    Patch("ReferenceRateHz", 77.0);
    Patch("MaxTailSpeedMps", 99.0);

    const core::Json History = Yard.Run("edit_history", core::Json::MakeObject(), Yard.Person);
    const core::Json& Listed = History["Steps"][1]["Changes"][0];
    CHECK(Listed["Target"] == "tuning spring_bone");
    CHECK(Listed["What"] == "ReferenceRateHz");
    CHECK(Listed["Before"] == core::ToCompactJsonText(ReferenceRateBefore));

    Yard.Run("edit_revert", {{"Step", 0}}, Yard.Person);
    CHECK(Read("ReferenceRateHz") == ReferenceRateBefore);
    CHECK(Read("MaxTailSpeedMps") == 99.0);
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
    Yard.Run("entity_despawn", {{"Uuid", PostUuid}}, Yard.Chat);
    const core::Json Undone = Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Undone["By"] == "agent");
    CHECK_FALSE(Undone["Changes"].IsEmpty());
    CHECK(Undone["RevivedUuids"].Size() == 2u);

    const core::Json Redone = Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    CHECK(Redone["RevivedUuids"].IsEmpty());

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    Yard.Move(PostUuid, 4.0, Yard.Chat);
    CHECK(Yard.RefusalOf("edit_redo", core::Json::MakeObject(), Yard.Person).contains("the AI made a new edit"));
}

TEST_CASE("A patch that changes nothing makes no undo step and no blank name is taken", "[agent][undo]") {
    YardEditor Yard;
    Yard.Run("entity_patch", {{"Uuid", PostUuid}, {"SetName", " Post "}}, Yard.Person);
    CHECK(Yard.Undo.GetSteps().empty());
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    CHECK(Yard.RefusalOf("entity_patch", {{"Uuid", PostUuid}, {"SetName", "  "}}, Yard.Person).contains("blank"));
}

TEST_CASE("An entity of the scene does not go under one that the game made", "[agent][undo]") {
    YardEditor Yard;
    const world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Player = World.Find<gameplay::PlayerComponent>();
    REQUIRE(World.IsSpawnedAtRuntime(Player));
    const core::Json Attach{
        {"Uuid", PostUuid},
        {"Components", {{"ChildOf", {{"Parent", World.GetUuid(Player).ToString()}}}}},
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
    Edit("entity_patch", {{"Uuid", PostUuid}, {"SetName", "Gate"}, {"Components", {{"Tag", {{"Tag", "wood"}}}}}});
    Edit("entity_patch", {{"Uuid", LampUuid}, {"RemoveComponents", {"PointLight"}}});
    Edit("entity_patch", {{"Uuid", LampUuid}, {"Components", {{"PointLight", {{"RangeM", 4.0}}}}}});
    Edit("entity_spawn", {{"Name", "Fence"}, {"Components", {{"Transform", {{"Position", {1.0, 2.0, 3.0}}}}}}});
    Edit("tuning_patch", {{"Domain", "spring_bone"}, {"Patch", {{"ReferenceRateHz", 77.0}}}});
    Edit("entity_despawn", {{"Uuid", PostUuid}});  // with its Lamp

    for (u32 Round = 0; Round < 2; ++Round) {
        for (usize Index = States.size() - 1u; Index-- > 0u;) {
            INFO("undo to state " << Index);
            CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["Problems"].IsEmpty());
            CHECK(Yard.Capture() == States[Index]);
        }
        for (usize Index = 1; Index < States.size(); ++Index) {
            INFO("redo to state " << Index);
            CHECK(Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person)["Problems"].IsEmpty());
            CHECK(Yard.Capture() == States[Index]);
        }
    }
}

TEST_CASE("edit_undo names each kind of thing it put back, and only those", "[agent][undo]") {
    YardEditor Yard;
    const auto UndoSummary = [&Yard] {
        return Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["Summary"];
    };
    Yard.Move(PostUuid, 1.0, Yard.Person);
    CHECK(UndoSummary() == "1 entities put back");
    Yard.Run("entity_spawn", {{"Name", "Fence"}}, Yard.Person);
    CHECK(UndoSummary() == "1 spawned entities removed");
    const core::Json Tuning{{"Domain", "spring_bone"}, {"Patch", {{"ReferenceRateHz", 77.0}}}};
    Yard.Run("tuning_patch", Tuning, Yard.Person);
    CHECK(UndoSummary() == "tuning 'spring_bone.ReferenceRateHz' restored");

    // One step of several kinds lists them all.
    Yard.Undo.BeginGroup(Yard.Person);
    Yard.Run("tuning_patch", Tuning, Yard.Person);
    Yard.Run("prefab_create", {{"Uuid", LampUuid}, {"Path", "game://prefabs/lamp.prefab.json"}}, Yard.Person);
    Yard.Undo.EndGroup(Yard.Person);
    CHECK(
        UndoSummary() == "1 entities put back; tuning 'spring_bone.ReferenceRateHz' restored; 1 prefab files restored"
    );
}

TEST_CASE("An AI cannot edit an entity while the person drags one of its values", "[agent][undo]") {
    YardEditor Yard;
    Yard.Undo.BeginGroup(Yard.Person, {std::string(LampUuid), "spring_bone"});
    Yard.Move(LampUuid, 1.0, Yard.Person);
    Yard.Move(LampUuid, 2.0, Yard.Person);

    const core::Json Patch{{"Uuid", LampUuid}, {"SetName", "Mine"}};
    CHECK(Yard.RefusalOf("entity_patch", Patch, Yard.Chat).contains("dragging"));
    CHECK(Yard.RefusalOf("entity_despawn", {{"Uuid", PostUuid}}, Yard.Chat).contains("dragging"));
    CHECK(Yard.RefusalOf("prefab_create", {{"Uuid", PostUuid}, {"Path", "game://prefabs/a.prefab.json"}}, Yard.Chat)
              .contains("dragging"));
    CHECK(Yard.RefusalOf("tuning_patch", {{"Domain", "spring_bone"}, {"Patch", {{"Enabled", false}}}}, Yard.Chat)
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
    Yard.Run("entity_despawn", {{"Uuid", LampUuid}}, Yard.Person);
    Yard.Run("scene_save", {{"Path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.GetSceneEdits().IsEmpty());
    REQUIRE(Yard.Undo.GetSteps().size() == 3u);  // saving is not an edit

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK_FALSE(Yard.Engine.GetSceneEdits().IsEmpty());
    Yard.Run("scene_save", {{"Path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK(Yard.Engine.GetWorld().FindEntityByName("Lamp").IsValid());
}

TEST_CASE("A failed edit leaves no undo step and a loaded scene drops the old scene's", "[agent][undo]") {
    YardEditor Yard;
    Yard.RefusalOf("tuning_patch", {{"Domain", "spring_bone"}, {"Patch", {{"NoSuch", 1}}}}, Yard.Person);
    Yard.RefusalOf("entity_patch", {{"Uuid", PostUuid}, {"Components", {{"NoSuch", 1}}}}, Yard.Person);
    CHECK(Yard.Undo.GetSteps().empty());

    const core::Json Before = Yard.Engine.GetWorld().TuningToJson("spring_bone", core::FieldFilter::Saved);
    Yard.Run("tuning_patch", {{"Domain", "spring_bone"}, {"Patch", {{"ReferenceRateHz", 77.0}}}}, Yard.Person);
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(PostUuid, 2.0, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["Problems"].Size() == 1u);
    CHECK(Yard.Undo.GetSteps().size() == 1u);
    CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["Problems"].IsEmpty());
    CHECK(Yard.Engine.GetWorld().TuningToJson("spring_bone", core::FieldFilter::Saved) == Before);
}

TEST_CASE("entity_duplicate copies a subtree and undo takes it back whole", "[agent][undo]") {
    YardEditor Yard;
    const core::Json Before = Yard.Capture();
    const core::Json Copy = Yard.Run("entity_duplicate", {{"Uuid", PostUuid}}, Yard.Person);
    REQUIRE(Copy["EntityUuids"].Size() == 2u);
    const std::string* const RootText = Copy["EntityUuids"].Element(0)->AsString();
    const std::string* const LampText = Copy["EntityUuids"].Element(1)->AsString();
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
        {{"Name", "Watcher"}, {"Components", {{"Transform", core::Json::MakeObject()}}}},
        Yard.Person
    );
    const std::string WatcherUuid = Watcher.StringOr("Uuid");
    Yard.Run(
        "entity_patch",
        {{"Uuid", WatcherUuid},
         {"Components", {{"Camera", core::Json::MakeObject()}, {"DepthOfField", {{"FocusTarget", PostUuid}}}}}},
        Yard.Person
    );
    const core::Json Before = Yard.Capture();
    const core::Json Copied =
        Yard.Run("entity_duplicate", {{"Uuid", WatcherUuid}, {"WithUuids", {PostUuid}}}, Yard.Person);
    REQUIRE(Copied["RootUuids"].Size() == 2u);
    CHECK(Copied["EntityUuids"].Size() == 3u);
    CHECK(Copied["Components"]["DepthOfField"]["FocusTarget"]["Uuid"] == Copied["RootUuids"][1]);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == Before);

    CHECK(Yard.RefusalOf("entity_duplicate", {{"Uuid", PostUuid}, {"WithUuids", {LampUuid}}}, Yard.Person)
              .contains("under another"));
}

TEST_CASE("KeepWorldTransform leaves an entity in place under a new parent and without one", "[agent][undo]") {
    YardEditor Yard;
    Yard.Run(
        "entity_patch",
        {{"Uuid", PostUuid},
         {"Components",
          {{"Transform", {{"Position", {5.0, 0.0, 0.0}}, {"Rotation", {0.0, 90.0, 0.0}}, {"Scale", {2, 2, 2}}}}}}},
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
        {{"Uuid", LampUuid}, {"RemoveComponents", {"ChildOf"}}, {"KeepWorldTransform", true}},
        Yard.Person
    );
    CHECK_FALSE(World.Has<world::ChildOfComponent>(Lamp));
    CheckInPlace();
    Yard.Run(
        "entity_patch",
        {{"Uuid", LampUuid}, {"Components", {{"ChildOf", {{"Parent", PostUuid}}}}}, {"KeepWorldTransform", true}},
        Yard.Person
    );
    CHECK(World.Has<world::ChildOfComponent>(Lamp));
    CheckInPlace();
}

TEST_CASE("An edit cannot mark an entity as made by the game", "[agent]") {
    YardEditor Yard;
    const core::Json Mark{{"Uuid", PostUuid}, {"Components", {{"RuntimeSpawned", core::Json::MakeObject()}}}};
    CHECK(Yard.RefusalOf("entity_patch", Mark, Yard.Person).contains("RuntimeSpawned"));
    Yard.Move(PostUuid, 2.0, Yard.Person);
    CHECK_FALSE(Yard.Engine.GetSceneEdits().IsEmpty());
}

TEST_CASE("sim_set_paused holds the simulation, and commands refuse unknown targets", "[agent]") {
    YardEditor Yard;
    Yard.Run("sim_set_paused", {{"Paused", true}}, Yard.Chat);
    CHECK(Yard.Engine.IsSimulationPaused());
    REQUIRE(Yard.Engine.StepFrames(3) == 3);
    const world::World& World = Yard.Engine.GetWorld();
    CHECK(World.TryGetResource<world::FixedTime>()->IsPaused());
    Yard.Run("sim_set_paused", {{"Paused", false}}, Yard.Chat);
    REQUIRE(Yard.Engine.StepFrames(1) == 1);
    CHECK_FALSE(World.TryGetResource<world::FixedTime>()->IsPaused());

    CHECK(Yard.RefusalOf("tuning_save", {{"Domain", "no_such"}}, Yard.Chat).contains("no_such"));
    CHECK(
        Yard.RefusalOf("entity_duplicate", {{"Uuid", "018f3a10-0000-4000-8000-0000000000ff"}}, Yard.Chat).size() > 0u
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

    Yard.Run("entity_patch", {{"Uuid", LampUuid}, {"RemoveComponents", {"ChildOf"}}}, Yard.Person);
    CHECK(GlobalX() == 0.0);
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(GlobalX() == 5.0);
}

TEST_CASE("scene_changes lists each unsaved change and who made it", "[agent][undo][scene_changes]") {
    YardEditor Yard;
    CHECK(Yard.Run("scene_changes", core::Json::MakeObject(), Yard.Person)["Entities"].IsEmpty());
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Run("entity_patch", {{"Uuid", PostUuid}, {"SetName", "Pole"}}, Yard.Chat);
    Yard.Run("entity_despawn", {{"Uuid", LampUuid}}, Yard.Person);
    const core::Json Fence = Yard.Run("entity_spawn", {{"Name", "Fence"}}, Yard.Chat);

    const core::Json Listed = Yard.Run("scene_changes", core::Json::MakeObject(), Yard.Chat);
    CHECK(Listed["ScenePath"] == ScenePath);
    std::map<std::string, core::Json> ByName;
    for (const core::Json& Entity : Listed["Entities"].Elements()) {
        ByName.emplace(Entity.StringOr("Name"), Entity);
    }
    REQUIRE(ByName.size() == 3u);
    CHECK(ByName.at("Pole")["State"] == "changed");
    CHECK(
        ByName.at("Pole")["Changes"] ==
        core::Json{
            {{"What", "Name"}, {"By", "agent"}},
            {{"What", "Transform.Position"}, {"By", "person"}, {"InFile", "[0.0,0.0,0.0]"}, {"Now", "[1.0,0.0,0.0]"}}
        }
    );
    CHECK(ByName.at("Lamp")["State"] == "deleted");
    CHECK(ByName.at("Lamp")["Changes"][0]["By"] == "person");
    CHECK(ByName.at("Fence")["State"] == "new");
    CHECK(ByName.at("Fence")["Changes"][0]["By"] == "agent");
}

TEST_CASE("scene_save with uuids saves only those entities and what the file needs with them", "[agent][undo]") {
    YardEditor Yard;
    const auto Saved = [&Yard] {
        std::map<std::string, core::Json> Entries;
        const core::Json File = test::ReadJsonFile(Yard.GameRoot.Path / "scenes" / "yard.scene.json");
        for (const core::Json& Entry : File["Entities"].Elements()) {
            Entries.emplace(Entry.StringOr("Name"), Entry);
        }
        return Entries;
    };
    SECTION("the other changes stay unsaved") {
        Yard.Move(PostUuid, 1.0, Yard.Person);
        Yard.Move(LampUuid, 2.0, Yard.Person);
        Yard.Run("scene_save", {{"Uuids", {PostUuid}}}, Yard.Person);
        CHECK(Saved().at("Post")["Components"]["Transform"]["Position"] == core::Json{1.0, 0.0, 0.0});
        CHECK(Saved().at("Lamp")["Components"]["Transform"]["Position"] == core::Json{0.0, 2.0, 0.0});
        const core::Json Left = Yard.Run("scene_changes", core::Json::MakeObject(), Yard.Person);
        REQUIRE(Left["Entities"].Size() == 1u);
        CHECK(Left["Entities"][0]["Uuid"] == LampUuid);
        CHECK(Yard.GetX(LampUuid) == 2.0);

        // Undoing the saved change makes it an unsaved one again and leaves the lamp's alone.
        Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
        Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
        CHECK(Yard.GetX(PostUuid) == 0.0);
        Yard.Run("scene_save", core::Json::MakeObject(), Yard.Person);
        // A field at its default is left out of the file.
        CHECK_FALSE(Saved().at("Post")["Components"]["Transform"].Contains("Position"));
    }
    SECTION("a new entity takes the new entity it is under") {
        const core::Json Fence = Yard.Run("entity_spawn", {{"Name", "Fence"}}, Yard.Person);
        const core::Json Hinge = Yard.Run(
            "entity_spawn",
            {{"Name", "Hinge"}, {"Components", {{"ChildOf", {{"Parent", Fence["Uuid"]}}}}}},
            Yard.Person
        );
        const core::Json Gate = Yard.Run("entity_spawn", {{"Name", "Gate"}}, Yard.Person);
        const core::Json Done = Yard.Run("scene_save", {{"Uuids", {Hinge["Uuid"]}}}, Yard.Person);
        CHECK(Done["EditedEntities"] == 2u);
        CHECK(Saved().contains("Fence"));
        CHECK(Saved().contains("Hinge"));
        CHECK_FALSE(Saved().contains("Gate"));
    }
    SECTION("a deleted entity takes what was deleted under it") {
        Yard.Run("entity_despawn", {{"Uuid", PostUuid}}, Yard.Person);
        Yard.Run("scene_save", {{"Uuids", {PostUuid}}}, Yard.Person);
        CHECK(Saved().empty());
        CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    }
    SECTION("an entity without a change, and uuids with a path, are refused") {
        CHECK(Yard.RefusalOf("scene_save", {{"Uuids", {PostUuid}}}, Yard.Person).contains("scene_changes"));
        Yard.Move(PostUuid, 1.0, Yard.Person);
        CHECK(Yard.RefusalOf("scene_save", {{"Uuids", {PostUuid}}, {"Path", ScenePath}}, Yard.Person)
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
            {{"Uuid", LampUuid},
             {"SetName", "Lantern"},
             {"Components", {{"Tag", {{"Tag", "light"}}}}},
             {"RemoveComponents", {"PointLight"}}},
            Yard.Chat
        );
        Picked = LampUuid;
    }
    SECTION("a deleted parent returns with its children") {
        Yard.Run("entity_despawn", {{"Uuid", PostUuid}}, Yard.Person);
        Picked = PostUuid;
    }
    SECTION("a deleted child returns with its parent") {
        Yard.Run("entity_despawn", {{"Uuid", PostUuid}}, Yard.Person);
        Picked = LampUuid;
    }
    SECTION("a file entity moved under a new one goes back to its own parent") {
        constexpr const char* FenceUuid = "018f3a10-0000-4000-8000-0000000000d3";
        Yard.Run("entity_spawn", {{"Name", "Fence"}, {"Uuid", FenceUuid}}, Yard.Person);
        Yard.Run(
            "entity_patch",
            {{"Uuid", LampUuid}, {"Components", {{"ChildOf", {{"Parent", FenceUuid}}}}}},
            Yard.Person
        );
        Picked = FenceUuid;
    }
    const core::Json Edited = Yard.Capture();
    REQUIRE(Picked != nullptr);
    Yard.Run("scene_discard", {{"Uuids", {Picked}}}, Yard.Person);
    CHECK(Yard.Capture() == AsInFile);
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == Edited);
}

TEST_CASE("Discarding one entity keeps the changes of the others", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(LampUuid, 2.0, Yard.Person);
    Yard.Run("scene_discard", {{"Uuids", {PostUuid}}}, Yard.Person);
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

    Yard.Run("entity_despawn", {{"Uuid", SparkUuid}}, Yard.Person);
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
    UnderPost["ChildOf"] = {{"Parent", PostUuid}};
    Yard.Undo.BeginGroup(Yard.Chat);
    Yard.Run("entity_despawn", {{"Uuid", PostUuid}}, Yard.Chat);
    Yard.Run("entity_spawn", {{"Uuid", PostUuid}, {"Name", "Post"}, {"Components", Transform}}, Yard.Chat);
    Yard.Run("entity_spawn", {{"Uuid", SparkUuid}, {"Name", "Spark"}, {"Components", UnderPost}}, Yard.Chat);
    Yard.Undo.EndGroup(Yard.Chat);

    Yard.Run("edit_revert", {{"Step", 0}}, Yard.Chat);
    Yard.Run("scene_save", {{"Path", ScenePath}}, Yard.Chat);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.Engine.GetWorld().FindEntityByName("Lamp").IsValid());
    CHECK_FALSE(Yard.Engine.GetWorld().FindEntityByName("Spark").IsValid());
}

TEST_CASE("Undoing the spawn of a saved entity that the game removed takes it out of the scene file", "[agent][undo]") {
    YardEditor Yard;
    Yard.Run("entity_spawn", {{"Name", "Key"}}, Yard.Person);
    Yard.Run("scene_save", {{"Path", ScenePath}}, Yard.Person);
    world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Key = World.FindEntityByName("Key");
    REQUIRE(World.IsAlive(Key));
    World.Despawn(Key);

    Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    Yard.Run("scene_save", {{"Path", ScenePath}}, Yard.Person);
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
    Yard.Run("entity_spawn", {{"Uuid", FenceUuid}, {"Name", "Fence"}}, Yard.Chat);
    Yard.Run("entity_patch", {{"Uuid", LampUuid}, {"Components", {{"ChildOf", {{"Parent", FenceUuid}}}}}}, Yard.Chat);
    Yard.Undo.EndGroup(Yard.Chat);

    CHECK(Yard.Undo.Undo(Yard.Engine).Problems.empty());
    CHECK(Yard.Capture() == Before);
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
}

TEST_CASE("Taking back an older spawn tells about the newer children that go with it", "[agent][undo]") {
    constexpr const char* FenceUuid = "018f3a10-0000-4000-8000-0000000000d5";
    constexpr const char* SignUuid = "018f3a10-0000-4000-8000-0000000000d6";
    YardEditor Yard;
    Yard.Run("entity_spawn", {{"Uuid", FenceUuid}, {"Name", "Fence"}}, Yard.Person);
    Yard.Run(
        "entity_spawn",
        {{"Uuid", SignUuid}, {"Name", "Sign"}, {"Components", {{"ChildOf", {{"Parent", FenceUuid}}}}}},
        Yard.Person
    );
    CHECK_FALSE(Yard.Run("edit_revert", {{"Step", 0}}, Yard.Person)["Problems"].IsEmpty());
    CHECK_FALSE(Yard.Capture()["Entities"].Contains(SignUuid));

    // A sign without its fence would make the saved scene unreadable.
    Yard.Run("scene_save", core::Json::MakeObject(), Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK_FALSE(Yard.Capture()["Entities"].Contains(SignUuid));
    CHECK(Yard.Capture()["Entities"].Contains(LampUuid));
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
        Editor.Run("entity_spawn", {{"Name", std::format("Crate{}", Index)}}, Editor.Chat);
    }
    const u64 Last = CountMoveAllocations(3.0);
    CAPTURE(First, Last);
    CHECK(Last < First + 300);
#else
    SKIP("Allocations are not counted in sanitizer and MSVC debug builds");
#endif
}
