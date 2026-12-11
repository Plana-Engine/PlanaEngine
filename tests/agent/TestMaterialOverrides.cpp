#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/AgentUndoJournal.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/Json.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"

// Live material look overrides (agent material_inspect / material_patch / material_reset).

namespace {

using namespace plana;

// The character close-up scene without a GPU: materials load from the cooked content, nothing renders.
[[nodiscard]] runtime::RuntimeConfig MakeCharacterSceneConfig() {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-material-override-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = std::string(PLANA_TEST_SCENE_DIR "/character_closeup.scene.json");
    return Config;
}

[[nodiscard]] core::Json Invoke(agent::AgentDispatcher& Dispatcher, std::string_view Method, const core::Json& Params) {
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    const bool Ok = plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error);
    INFO(Method << " -> " << Error);
    REQUIRE(Ok);
    return Result;
}

}  // namespace

TEST_CASE("material_inspect / material_patch / material_reset override cooked looks live", "[agent][material]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const runtime::RuntimeConfig Config = MakeCharacterSceneConfig();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    // 1. A model name lists the materials its meshes use, in the cook.json vocabulary.
    core::Result<core::Json> Inspected = agent::InspectMaterials(Engine, "engine://models/toon_test_kit");
    REQUIRE(Inspected.has_value());
    core::Json Listed = std::move(Inspected).value();
    REQUIRE(Listed["materials"].Size() >= 7u);
    core::Json Cloth;
    for (const core::Json& Entry : Listed["materials"].Elements()) {
        if (Entry["path"] == "engine://models/toon_test_kit/mat_5") {
            Cloth = Entry;
        }
    }
    REQUIRE(Cloth.IsObject());
    CHECK(Cloth["source_name"] == "Kit_Tops_CLOTH");
    CHECK(Cloth["overridden"] == false);
    CHECK(Cloth["values"]["role"] == "Cloth");
    CHECK(Cloth["values"]["shading_model"] == "Toon");

    // 2. A patch keeps unnamed fields, reports only the changed ones as a ready cook.json rule, and reaches the
    //    render scene.
    core::Result<core::Json> PatchedResult = agent::PatchMaterial(
        Engine,
        "engine://models/toon_test_kit/mat_5",
        {{"role", "Hair"}, {"toon_params", core::Json::MakeArray({0.5})}}
    );
    REQUIRE(PatchedResult.has_value());
    core::Json Patched = std::move(PatchedResult).value();
    CHECK(Patched["values"]["role"] == "Hair");
    CHECK(Patched["values"]["toon_params"] == core::Json{0.5, 1.0, 1.0, 1.0});
    CHECK(
        Patched["cook_json_rule"] ==
        core::Json{{"name", "Kit_Tops_CLOTH"}, {"role", "Hair"}, {"toon_params", {0.5, 1.0, 1.0, 1.0}}}
    );
    const render::RenderScene Scene = Engine.BuildWorldRenderScene();
    REQUIRE(Scene.MaterialOverrides != nullptr);
    const auto Found = Scene.MaterialOverrides->find("engine://models/toon_test_kit/mat_5");
    REQUIRE(Found != Scene.MaterialOverrides->end());
    CHECK(Found->second.PartRole == asset::MaterialPartRole::Hair);

    // A second patch builds on the first.
    PatchedResult = agent::PatchMaterial(Engine, "engine://models/toon_test_kit/mat_5", {{"outline", false}});
    REQUIRE(PatchedResult.has_value());
    Patched = std::move(PatchedResult).value();
    CHECK(Patched["values"]["role"] == "Hair");
    CHECK(Patched["values"]["outline"] == false);

    // 3. Bad input changes nothing.
    const core::Result<core::Json> UnknownField = agent::PatchMaterial(
        Engine,
        "engine://models/toon_test_kit/mat_5",
        {{"base_color", core::Json::MakeArray({1.0})}}
    );
    REQUIRE_FALSE(UnknownField.has_value());
    CHECK(UnknownField.error().Code == core::ErrorCode::InvalidData);
    CHECK_FALSE(agent::PatchMaterial(Engine, "engine://models/toon_test_kit/mat_5", {{"role", "Tail"}}).has_value());
    CHECK_FALSE(
        agent::PatchMaterial(Engine, "engine://models/toon_test_kit/mat_5", {{"toon_params", {1, 2, 3, 4, 5}}})
            .has_value()
    );
    const core::Result<core::Json> Missing =
        agent::PatchMaterial(Engine, "engine://models/toon_test_kit/no_such_mat", {{"role", "Hair"}});
    REQUIRE_FALSE(Missing.has_value());
    CHECK(Missing.error().Code == core::ErrorCode::NotFound);
    Inspected = agent::InspectMaterials(Engine, "engine://models/toon_test_kit/mat_5");
    REQUIRE(Inspected.has_value());
    Listed = std::move(Inspected).value();
    CHECK(Listed["materials"][0]["overridden"] == true);
    CHECK(Listed["materials"][0]["values"]["role"] == "Hair");
    CHECK(Listed["materials"][0]["values"]["outline"] == false);
    CHECK(Listed["materials"][0]["cooked"]["role"] == "Cloth");

    // 4. Reset drops the override; a scene extracted before keeps its own snapshot.
    CHECK(agent::ResetMaterialOverrides(Engine, "engine://models/toon_test_kit/mat_5") == 1u);
    CHECK(agent::ResetMaterialOverrides(Engine, {}) == 0u);
    CHECK(Engine.BuildWorldRenderScene().MaterialOverrides == nullptr);
    CHECK(Scene.MaterialOverrides->contains("engine://models/toon_test_kit/mat_5"));

    Engine.Shutdown();
}

TEST_CASE(
    "Material tools run through the agent dispatcher, and undoing a turn puts the overrides back",
    "[agent][material]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeCharacterSceneConfig()));
    agent::AgentDispatcher Dispatcher(Engine);
    agent::AgentUndoJournal Journal;
    Dispatcher.SetUndoJournal(&Journal);
    const std::string Cloth = "engine://models/toon_test_kit/mat_5";

    // An override made before the AI's turn.
    REQUIRE(agent::PatchMaterial(Engine, Cloth, {{"role", "Hair"}}).has_value());

    Journal.BeginTurn(Engine);
    const core::Json Listed = Invoke(Dispatcher, "material_inspect", {{"target", "engine://models/toon_test_kit"}});
    std::string Other;
    for (const core::Json& Entry : Listed["materials"].Elements()) {
        if (Entry["path"] != Cloth) {
            Other = *Entry["path"].AsString();
            break;
        }
    }
    REQUIRE_FALSE(Other.empty());
    const core::Json OtherPatched =
        Invoke(Dispatcher, "material_patch", {{"path", Other}, {"fields", {{"outline", false}}}});
    CHECK(OtherPatched["values"]["outline"] == false);
    CHECK(Invoke(Dispatcher, "material_reset", {{"path", Cloth}})["reset"] == 1);
    CHECK(Invoke(Dispatcher, "material_reset", {{"path", Cloth}})["reset"] == 0);  // no override left there
    REQUIRE(Journal.EndTurn());
    CHECK(Journal.GetLastTurnSummary().ChangedMaterials);

    // Undo: the overrides are what they were before the turn.
    const agent::AgentUndoResult Undone = Journal.UndoLastTurn(Engine);
    CHECK(Undone.MaterialsRestored);
    CHECK(Undone.Problems.empty());
    const core::Json After = agent::CaptureMaterialOverrides(Engine);
    REQUIRE(After.Contains(Cloth));
    CHECK(After[Cloth]["role"] == "Hair");
    CHECK_FALSE(After.Contains(Other));

    // Restoring reports what it cannot put back, after restoring the rest.
    CHECK_FALSE(agent::RestoreMaterialOverrides(Engine, core::Json::MakeArray()).has_value());
    const core::Result<void> PartlyRestored = agent::RestoreMaterialOverrides(
        Engine,
        {{Cloth, {{"role", "Cloth"}}}, {"engine://models/toon_test_kit/no_such_mat", {{"role", "Hair"}}}}
    );
    REQUIRE_FALSE(PartlyRestored.has_value());
    CHECK(PartlyRestored.error().Code == core::ErrorCode::NotFound);
    CHECK(PartlyRestored.error().Message.find("no_such_mat") != std::string::npos);
    CHECK(agent::CaptureMaterialOverrides(Engine)[Cloth]["role"] == "Cloth");

    Dispatcher.SetUndoJournal(nullptr);
    Engine.Shutdown();
}
