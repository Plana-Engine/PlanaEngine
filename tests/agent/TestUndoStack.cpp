// The one undo history of the person and the agents (agent::UndoStack behind edit_undo / edit_redo).

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* PostUuid = "018f3a10-0000-4000-8000-0000000000d1";
constexpr const char* LampUuid = "018f3a10-0000-4000-8000-0000000000d2";
constexpr std::string_view ScenePath = "game://scenes/yard.scene.json";

// A scene file with a Post and a Lamp under it, its Runtime and the commands that edit it.
struct YardEditor {
    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory GameRoot{"plana_undo_stack"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};
    agent::UndoStack& Undo = Commands.GetUndoStack();
    const agent::EditSource Person = agent::EditSource::Human();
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
    [[nodiscard]] std::string RefusalOf(
        std::string_view Name,
        const core::Json& Params,
        const agent::EditSource& Source
    ) {
        const core::Result<core::Json> Done = Commands.Invoke(Name, Params, Source);
        REQUIRE_FALSE(Done.has_value());
        return Done.error().Message;
    }
    void Move(const char* Uuid, double X, const agent::EditSource& Source) {
        (void)Run(
            "entity_patch",
            {{"uuid", Uuid}, {"components", {{"Transform", {{"position", {X, 0.0, 0.0}}}}}}},
            Source
        );
    }
    [[nodiscard]] double GetX(const char* Uuid) {
        core::Uuid Id;
        REQUIRE(core::Uuid::TryParse(Uuid, Id));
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
            {"animation", World.TuningToJson("animation", core::FieldFilter::Saved)},
        };
    }
};

}  // namespace

TEST_CASE("Edits of the person and an AI undo newest first, one step each, and redo in order", "[agent][undo]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 1.0, Yard.Person);
    const u64 Reply = Yard.Undo.BeginGroup(Yard.Chat);
    Yard.Move(PostUuid, 2.0, Yard.Chat);
    (void)Yard.Run("entity_spawn", {{"name", "Fence"}}, Yard.Chat);
    Yard.Undo.EndGroup(Yard.Chat);
    Yard.Move(PostUuid, 3.0, Yard.Person);
    REQUIRE(Yard.Undo.GetSteps().size() == 3u);
    CHECK(Yard.Undo.GetSteps()[1].GetGroup() == Reply);
    CHECK(Yard.Undo.GetSteps()[1].GetSource() == Yard.Chat);

    // An AI never takes back the person's edit.
    CHECK(Yard.RefusalOf("edit_undo", core::Json::MakeObject(), Yard.Chat).contains("not yours"));
    CHECK(Yard.GetX(PostUuid) == 3.0);

    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK_FALSE(Yard.Engine.GetWorld().FindEntityByName("Fence").IsValid());
    CHECK_FALSE(Yard.Undo.HasStepOf(Reply));
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 0.0);
    CHECK(Yard.Engine.GetSceneEdits().IsEmpty());
    CHECK(Yard.RefusalOf("edit_undo", core::Json::MakeObject(), Yard.Person).contains("nothing to undo"));

    (void)Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    (void)Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    CHECK(Yard.Engine.GetWorld().FindEntityByName("Fence").IsValid());
    CHECK(Yard.Undo.HasStepOf(Reply));

    Yard.Move(PostUuid, 9.0, Yard.Chat);  // a new edit: the person's third move cannot be redone any more
    CHECK(Yard.RefusalOf("edit_redo", core::Json::MakeObject(), Yard.Person).contains("nothing to redo"));
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Chat);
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
    (void)Yard.Run("edit_revert", {{"step", 1}}, Yard.Person);
    CHECK(Yard.GetX(LampUuid) == 0.0);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    REQUIRE(Yard.Undo.GetSteps().size() == 4u);
    CHECK(Yard.Undo.GetSteps().back().GetSource() == Yard.Person);

    // The revert is an edit of its own: undo brings the AI's move back.
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(LampUuid) == 5.0);
    CHECK(Yard.RefusalOf("edit_revert", {{"step", 7}}, Yard.Person).contains("no step 7"));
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
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 2.0);
    CHECK(Yard.GetX(LampUuid) == 5.0);
}

TEST_CASE("Undoing every kind of edit and redoing it gives the same world both ways", "[agent][undo]") {
    YardEditor Yard;
    std::vector<core::Json> States{Yard.Capture()};
    const auto Edit = [&](std::string_view Name, const core::Json& Params) {
        (void)Yard.Run(Name, Params, Yard.Person);
        States.push_back(Yard.Capture());
        CHECK(States.back() != States[States.size() - 2u]);
    };
    Edit("entity_patch", {{"uuid", PostUuid}, {"set_name", "Gate"}, {"components", {{"Tag", {{"tag", "wood"}}}}}});
    Edit("entity_patch", {{"uuid", LampUuid}, {"remove_components", {"PointLight"}}});
    Edit("entity_patch", {{"uuid", LampUuid}, {"components", {{"PointLight", {{"range_m", 4.0}}}}}});
    Edit("entity_spawn", {{"name", "Fence"}, {"components", {{"Transform", {{"position", {1.0, 2.0, 3.0}}}}}}});
    Edit("tuning_patch", {{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", 77.0}}}});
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
    (void)Yard.Run("entity_spawn", {{"name", "Fence"}}, Yard.Person);
    CHECK(UndoSummary() == "1 spawned entities removed");
    const core::Json Tuning{{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", 77.0}}}};
    (void)Yard.Run("tuning_patch", Tuning, Yard.Person);
    CHECK(UndoSummary() == "tuning 'animation' restored");

    // One step of several kinds lists them all.
    Yard.Undo.BeginGroup(Yard.Person);
    (void)Yard.Run("tuning_patch", Tuning, Yard.Person);
    (void)Yard.Run("prefab_create", {{"uuid", LampUuid}, {"path", "game://prefabs/lamp.prefab.json"}}, Yard.Person);
    Yard.Undo.EndGroup(Yard.Person);
    CHECK(UndoSummary() == "1 entities put back; tuning 'animation' restored; 1 prefab files restored");
}

TEST_CASE("An AI cannot edit an entity while the person drags one of its values", "[agent][undo]") {
    YardEditor Yard;
    core::Uuid Lamp;
    REQUIRE(core::Uuid::TryParse(LampUuid, Lamp));
    Yard.Undo.BeginGroup(Yard.Person, {Lamp});
    Yard.Move(LampUuid, 1.0, Yard.Person);
    Yard.Move(LampUuid, 2.0, Yard.Person);

    const core::Json Patch{{"uuid", LampUuid}, {"set_name", "Mine"}};
    CHECK(Yard.RefusalOf("entity_patch", Patch, Yard.Chat).contains("dragging"));
    CHECK(Yard.RefusalOf("entity_despawn", {{"uuid", PostUuid}}, Yard.Chat).contains("dragging"));
    CHECK(Yard.RefusalOf("prefab_create", {{"uuid", PostUuid}, {"path", "game://prefabs/a.prefab.json"}}, Yard.Chat)
              .contains("dragging"));
    CHECK(Yard.RefusalOf("edit_undo", core::Json::MakeObject(), Yard.Chat).contains("not yours"));
    REQUIRE(Yard.Undo.GetSteps().size() == 1u);  // the drag; a refused command leaves no step
    Yard.Move(PostUuid, 4.0, Yard.Chat);  // another entity is free

    Yard.Undo.EndGroup(Yard.Person);
    (void)Yard.Run("entity_patch", Patch, Yard.Chat);
}

TEST_CASE("Undoing an edit after it was saved is an unsaved change again", "[agent][undo][scene]") {
    YardEditor Yard;
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(PostUuid, 2.0, Yard.Person);
    (void)Yard.Run("entity_despawn", {{"uuid", LampUuid}}, Yard.Person);
    (void)Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.GetSceneEdits().IsEmpty());
    REQUIRE(Yard.Undo.GetSteps().size() == 3u);  // saving is not an edit

    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK_FALSE(Yard.Engine.GetSceneEdits().IsEmpty());
    (void)Yard.Run("scene_save", {{"path", ScenePath}}, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.GetX(PostUuid) == 1.0);
    CHECK(Yard.Engine.GetWorld().FindEntityByName("Lamp").IsValid());
}

TEST_CASE("A failed edit leaves no undo step and a loaded scene drops the old scene's", "[agent][undo]") {
    YardEditor Yard;
    (void)Yard.RefusalOf("tuning_patch", {{"domain", "animation"}, {"patch", {{"no_such", 1}}}}, Yard.Person);
    (void)Yard.RefusalOf("entity_patch", {{"uuid", PostUuid}, {"components", {{"NoSuch", 1}}}}, Yard.Person);
    CHECK(Yard.Undo.GetSteps().empty());

    const core::Json Before = Yard.Engine.GetWorld().TuningToJson("animation", core::FieldFilter::Saved);
    (void)Yard
        .Run("tuning_patch", {{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", 77.0}}}}, Yard.Person);
    Yard.Move(PostUuid, 1.0, Yard.Person);
    Yard.Move(PostUuid, 2.0, Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["problems"].Size() == 1u);
    CHECK(Yard.Undo.GetSteps().size() == 1u);
    CHECK(Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person)["problems"].IsEmpty());
    CHECK(Yard.Engine.GetWorld().TuningToJson("animation", core::FieldFilter::Saved) == Before);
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
    core::Uuid LampId;
    REQUIRE(core::Uuid::TryParse(*LampText, LampId));
    const world::World& World = Yard.Engine.GetWorld();
    const world::EntityId Lamp = World.FindEntityByUuid(LampId);
    REQUIRE(World.IsAlive(Lamp));
    CHECK(World.Get<world::ChildOfComponent>(Lamp).Parent.Id.ToString() == *RootText);
    CHECK(World.Has<world::PointLightComponent>(Lamp));

    const core::Json After = Yard.Capture();
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == Before);
    (void)Yard.Run("edit_redo", core::Json::MakeObject(), Yard.Person);
    CHECK(Yard.Capture() == After);

    (void)Yard.Run("scene_save", core::Json::MakeObject(), Yard.Person);
    REQUIRE(Yard.Engine.LoadScene(ScenePath));
    CHECK(World.IsAlive(World.FindEntityByUuid(LampId)));
}

TEST_CASE("sim_set_paused holds the simulation, and commands refuse unknown targets", "[agent]") {
    YardEditor Yard;
    (void)Yard.Run("sim_set_paused", {{"paused", true}}, Yard.Chat);
    CHECK(Yard.Engine.IsSimulationPaused());
    REQUIRE(Yard.Engine.StepFrames(3) == 3);
    const world::World& World = Yard.Engine.GetWorld();
    CHECK(World.TryGetResource<world::FixedTime>()->IsPaused());
    (void)Yard.Run("sim_set_paused", {{"paused", false}}, Yard.Chat);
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
    core::Uuid Lamp;
    REQUIRE(core::Uuid::TryParse(LampUuid, Lamp));
    const world::World& World = Yard.Engine.GetWorld();
    const auto GlobalX = [&] {
        return World.Get<world::GlobalTransformComponent>(World.FindEntityByUuid(Lamp)).Position.X;
    };
    REQUIRE(GlobalX() == 5.0);

    (void)Yard.Run("entity_patch", {{"uuid", LampUuid}, {"remove_components", {"ChildOf"}}}, Yard.Person);
    CHECK(GlobalX() == 0.0);
    (void)Yard.Run("edit_undo", core::Json::MakeObject(), Yard.Person);
    CHECK(GlobalX() == 5.0);
}
