#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeCharacterSceneConfig() {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-material-override-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/character_closeup.scene.json";
    Config.GameContentRootDirectory = test::GetTestGameContentDirectory().string();
    return Config;
}

core::Json Invoke(agent::AgentDispatcher& Dispatcher, std::string_view Method, const core::Json& Params) {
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

    core::Result<core::Json> Inspected =
        agent::InspectMaterials(Engine, "engine://models/toon_test_kit/toon_test_kit.gltf");
    REQUIRE(Inspected.has_value());
    core::Json Listed = std::move(Inspected).value();
    REQUIRE(Listed["Materials"].Size() >= 7u);
    core::Json Cloth;
    for (const core::Json& Entry : Listed["Materials"].Elements()) {
        if (Entry["Path"] == "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5") {
            Cloth = Entry;
        }
    }
    REQUIRE(Cloth.IsObject());
    CHECK(Cloth["SourceName"] == "Kit_Tops_CLOTH");
    CHECK(Cloth["Overridden"] == false);
    CHECK(Cloth["Values"]["Role"] == "Cloth");
    CHECK(Cloth["Values"]["ShadingModel"] == "Toon");

    core::Result<core::Json> PatchedResult = agent::PatchMaterial(
        Engine,
        "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5",
        {{"Role", "Hair"}, {"ToonParams", core::Json::MakeArray({0.5})}}
    );
    REQUIRE(PatchedResult.has_value());
    core::Json Patched = std::move(PatchedResult).value();
    CHECK(Patched["Values"]["Role"] == "Hair");
    CHECK(Patched["Values"]["ToonParams"] == core::Json{0.5, 1.0, 1.0, 1.0});
    CHECK(
        Patched["CookJsonRule"] ==
        core::Json{{"Name", "Kit_Tops_CLOTH"}, {"Role", "Hair"}, {"ToonParams", {0.5, 1.0, 1.0, 1.0}}}
    );
    const render::RenderScene Scene = Engine.BuildWorldRenderScene();
    REQUIRE(Scene.MaterialOverrides != nullptr);
    const auto Found = Scene.MaterialOverrides->find("engine://models/toon_test_kit/toon_test_kit.gltf/mat_5");
    REQUIRE(Found != Scene.MaterialOverrides->end());
    CHECK(Found->second.PartRole == asset::MaterialPartRole::Hair);

    PatchedResult =
        agent::PatchMaterial(Engine, "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5", {{"Outline", false}});
    REQUIRE(PatchedResult.has_value());
    Patched = std::move(PatchedResult).value();
    CHECK(Patched["Values"]["Role"] == "Hair");
    CHECK(Patched["Values"]["Outline"] == false);

    const core::Result<core::Json> UnknownField = agent::PatchMaterial(
        Engine,
        "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5",
        {{"BaseColor", core::Json::MakeArray({1.0})}}
    );
    REQUIRE_FALSE(UnknownField.has_value());
    CHECK(UnknownField.error().Code == core::ErrorCode::InvalidData);
    CHECK_FALSE(
        agent::PatchMaterial(Engine, "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5", {{"Role", "Tail"}})
            .has_value()
    );
    CHECK_FALSE(
        agent::PatchMaterial(
            Engine,
            "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5",
            {{"ToonParams", {1, 2, 3, 4, 5}}}
        ).has_value()
    );
    const core::Result<core::Json> Missing = agent::PatchMaterial(
        Engine,
        "engine://models/toon_test_kit/toon_test_kit.gltf/no_such_mat",
        {{"Role", "Hair"}}
    );
    REQUIRE_FALSE(Missing.has_value());
    CHECK(Missing.error().Code == core::ErrorCode::NotFound);
    Inspected = agent::InspectMaterials(Engine, "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5");
    REQUIRE(Inspected.has_value());
    Listed = std::move(Inspected).value();
    CHECK(Listed["Materials"][0]["Overridden"] == true);
    CHECK(Listed["Materials"][0]["Values"]["Role"] == "Hair");
    CHECK(Listed["Materials"][0]["Values"]["Outline"] == false);
    CHECK(Listed["Materials"][0]["Cooked"]["Role"] == "Cloth");

    CHECK(runtime::ResetMaterialOverrides(Engine, "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5") == 1u);
    CHECK(runtime::ResetMaterialOverrides(Engine, {}) == 0u);
    CHECK(Engine.BuildWorldRenderScene().MaterialOverrides == nullptr);
    CHECK(Scene.MaterialOverrides->contains("engine://models/toon_test_kit/toon_test_kit.gltf/mat_5"));

    Engine.Shutdown();
}

TEST_CASE(
    "Material tools run through the agent dispatcher, and undoing a turn puts the overrides back",
    "[agent][material]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeCharacterSceneConfig()));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    agent::UndoStack& Undo = Commands.GetUndoStack();
    const agent::EditSource Session = agent::EditSource::Agent("test");
    const std::string Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";

    REQUIRE(agent::PatchMaterial(Engine, Cloth, {{"Role", "Hair"}}).has_value());

    const u64 Turn = Undo.BeginGroup(Session);
    const core::Json Listed =
        Invoke(Dispatcher, "material_inspect", {{"Target", "engine://models/toon_test_kit/toon_test_kit.gltf"}});
    std::string Other;
    for (const core::Json& Entry : Listed["Materials"].Elements()) {
        if (Entry["Path"] != Cloth) {
            Other = *Entry["Path"].AsString();
            break;
        }
    }
    REQUIRE_FALSE(Other.empty());
    const core::Json OtherPatched =
        Invoke(Dispatcher, "material_patch", {{"Path", Other}, {"Fields", {{"Outline", false}}}});
    CHECK(OtherPatched["Values"]["Outline"] == false);
    CHECK(Invoke(Dispatcher, "material_reset", {{"Path", Cloth}})["Reset"] == 1);
    CHECK(Invoke(Dispatcher, "material_reset", {{"Path", Cloth}})["Reset"] == 0);  // no override left there
    Undo.EndGroup(Session);
    REQUIRE(Undo.HasStepOf(Turn));
    CHECK(Undo.TryGetNextUndo()->Summarize(Engine).ChangedMaterials);

    const agent::UndoResult Undone = Undo.Undo(Engine);
    CHECK(Undone.MaterialsRestored);
    CHECK(Undone.Problems.empty());
    const core::Json After = runtime::CaptureMaterialOverrides(Engine);
    REQUIRE(After.Contains(Cloth));
    CHECK(After[Cloth]["Role"] == "Hair");
    CHECK_FALSE(After.Contains(Other));

    const core::Result<void> Missing = runtime::RestoreMaterialLook(
        Engine,
        "engine://models/toon_test_kit/toon_test_kit.gltf/no_such_mat",
        {{"Role", "Hair"}}
    );
    REQUIRE_FALSE(Missing.has_value());
    CHECK(Missing.error().Code == core::ErrorCode::NotFound);
    CHECK(Missing.error().Message.find("no_such_mat") != std::string::npos);
    REQUIRE(runtime::RestoreMaterialLook(Engine, Cloth, {{"Outline", false}}).has_value());
    CHECK(runtime::CaptureMaterialOverrides(Engine)[Cloth]["Role"] == "Hair");
    CHECK(runtime::CaptureMaterialOverrides(Engine)[Cloth]["Outline"] == false);

    Engine.Shutdown();
}

TEST_CASE("Taking back an older material step keeps the newer looks", "[agent][material][undo]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeCharacterSceneConfig()));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const std::string Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";
    const std::string Hair = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_2";
    const core::Json ClothBefore = runtime::DescribeMaterialLook(Engine, Cloth);

    Invoke(Dispatcher, "material_patch", {{"Path", Cloth}, {"Fields", {{"Role", "Hair"}}}});
    Invoke(Dispatcher, "material_patch", {{"Path", Cloth}, {"Fields", {{"Outline", false}}}});
    Invoke(Dispatcher, "material_patch", {{"Path", Hair}, {"Fields", {{"Outline", false}}}});
    Invoke(Dispatcher, "edit_revert", {{"Step", 0}});

    CHECK(runtime::DescribeMaterialLook(Engine, Cloth)["Role"] == ClothBefore["Role"]);
    CHECK(runtime::DescribeMaterialLook(Engine, Cloth)["Outline"] == false);
    CHECK(runtime::DescribeMaterialLook(Engine, Hair)["Outline"] == false);

    Invoke(Dispatcher, "edit_revert", {{"Step", 1}});
    CHECK(runtime::DescribeMaterialLook(Engine, Cloth) == ClothBefore);
    CHECK_FALSE(runtime::CaptureMaterialOverrides(Engine).Contains(Cloth));

    Engine.Shutdown();
}

TEST_CASE("material_reset is an undo step only when it took an override off", "[agent][material][undo]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeCharacterSceneConfig()));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const agent::UndoStack& Undo = Commands.GetUndoStack();
    const std::string Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";

    CHECK(Invoke(Dispatcher, "material_reset", {{"Path", Cloth}})["Reset"] == 0);
    CHECK(Undo.GetSteps().empty());

    Invoke(Dispatcher, "material_patch", {{"Path", Cloth}, {"Fields", {{"Role", "Hair"}}}});
    CHECK(Invoke(Dispatcher, "material_reset", {{"Path", Cloth}})["Reset"] == 1);
    REQUIRE(Undo.GetSteps().size() == 2u);
    CHECK(Invoke(Dispatcher, "edit_undo", core::Json::MakeObject())["Summary"] == "material looks restored");
    CHECK(runtime::CaptureMaterialOverrides(Engine)[Cloth]["Role"] == "Hair");

    Engine.Shutdown();
}

TEST_CASE("material_save changes only the rule of the saved material", "[agent][material]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Content{"plana_material_save_shared_rule"};
    const std::filesystem::path KitFolder = Content.Path / "models" / "toon_test_kit";
    std::filesystem::create_directories(KitFolder);
    std::ofstream(KitFolder / "toon_test_kit.gltf") << "{}";
    // `match` finds its text anywhere in a name, so this rule covers more materials than the saved one.
    const core::Json Shared{{"Match", "Kit_Tops_CLOTH"}, {"Role", "Cloth"}, {"Roughness", 0.75}};
    std::ofstream(KitFolder / "toon_test_kit.gltf.cook.json")
        << core::ToCompactJsonText({{"Materials", core::Json::MakeArray({Shared})}});

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeCharacterSceneConfig()));
    Engine.GetVfs().MountDirectory("engine", Content.Path.string(), 1000, true);
    constexpr std::string_view Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";
    const auto SaveRoughness = [&](f64 Roughness) {
        REQUIRE(agent::PatchMaterial(Engine, Cloth, {{"Roughness", Roughness}}).has_value());
        REQUIRE(agent::SaveMaterial(Engine, Cloth).has_value());
        std::ifstream File(KitFolder / "toon_test_kit.gltf.cook.json");
        const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
        return test::ValueOf(core::Json::Parse(Text));
    };

    CHECK(
        SaveRoughness(0.25)["Materials"] ==
        core::Json::MakeArray({Shared, {{"Name", "Kit_Tops_CLOTH"}, {"Roughness", 0.25}}})
    );
    CHECK(
        SaveRoughness(0.5)["Materials"] ==
        core::Json::MakeArray({Shared, {{"Name", "Kit_Tops_CLOTH"}, {"Roughness", 0.5}}})
    );
    Engine.Shutdown();
}

TEST_CASE(
    "material_save writes the live look into the model's cook.json or the material instance file",
    "[agent][material]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Content{"plana_material_save"};
    const std::filesystem::path KitFolder = Content.Path / "models" / "toon_test_kit";
    std::filesystem::create_directories(KitFolder);
    std::filesystem::copy_file(
        plana::test::GetContentDirectory() / "models" / "toon_test_kit" / "toon_test_kit.gltf.cook.json",
        KitFolder / "toon_test_kit.gltf.cook.json"
    );
    std::ofstream(KitFolder / "toon_test_kit.gltf") << "{}";

    const runtime::RuntimeConfig Config = MakeCharacterSceneConfig();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.GetVfs().MountDirectory("engine", Content.Path.string(), 1000, true);
    constexpr std::string_view Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";

    const core::Result<core::Json> Unchanged = agent::SaveMaterial(Engine, Cloth);
    REQUIRE_FALSE(Unchanged.has_value());
    CHECK(Unchanged.error().Code == core::ErrorCode::NotFound);

    REQUIRE(agent::PatchMaterial(Engine, Cloth, {{"Role", "Hair"}, {"Roughness", 0.25}}).has_value());

    SECTION("a model material gets a last rule of its own") {
        const core::Result<core::Json> Saved = agent::SaveMaterial(Engine, Cloth);
        REQUIRE(Saved.has_value());
        CHECK((*Saved)["File"] == "engine://models/toon_test_kit/toon_test_kit.gltf.cook.json");
        CHECK((*Saved)["Saved"] == core::Json{{"Role", "Hair"}, {"Roughness", 0.25}});

        std::ifstream File(KitFolder / "toon_test_kit.gltf.cook.json");
        const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
        const core::Json Sidecar = test::ValueOf(core::Json::Parse(Text));
        REQUIRE(Sidecar.IsObject());
        const core::Json& Rules = Sidecar["Materials"];
        const core::Json& Last = Rules[Rules.Size() - 1u];
        CHECK(Last == core::Json{{"Name", "Kit_Tops_CLOTH"}, {"Role", "Hair"}, {"Roughness", 0.25}});
        CHECK(Sidecar["OutlineNormals"] == true);
        CHECK(Engine.GetMaterialOverrides()->contains(Cloth));
    }
    SECTION("a material instance takes the changed keys") {
        constexpr std::string_view Paint = "engine://models/toon_test_kit/paint.material.json";
        std::ofstream(KitFolder / "paint.material.json") << R"({"Metallic": 1.0})";
        const asset::MaterialLease Lease =
            Engine.GetAssetManager().RegisterMemoryMaterial(Paint, asset::MaterialAssetData{});
        REQUIRE(agent::PatchMaterial(Engine, Paint, {{"Role", "Hair"}, {"Roughness", 0.25}}).has_value());

        const core::Result<core::Json> Saved = agent::SaveMaterial(Engine, Paint);
        REQUIRE(Saved.has_value());
        CHECK((*Saved)["File"] == core::Json(std::string(Paint)));
        std::ifstream File(KitFolder / "paint.material.json");
        const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
        CHECK(
            test::ValueOf(core::Json::Parse(Text)) ==
            core::Json{{"Metallic", 1.0}, {"Role", "Hair"}, {"Roughness", 0.25}}
        );
    }
    SECTION("taking a saved change back can be saved too") {
        constexpr std::string_view Paint = "engine://models/toon_test_kit/paint.material.json";
        std::ofstream(KitFolder / "paint.material.json") << R"({})";
        const asset::MaterialLease Lease =
            Engine.GetAssetManager().RegisterMemoryMaterial(Paint, asset::MaterialAssetData{});
        const core::Json Before = runtime::DescribeMaterialLook(Engine, Paint);
        REQUIRE(agent::PatchMaterial(Engine, Paint, {{"Roughness", 0.25}}).has_value());
        REQUIRE(agent::SaveMaterial(Engine, Paint).has_value());
        CHECK_FALSE(runtime::CaptureUnsavedMaterials(Engine).Contains(Paint));

        REQUIRE(runtime::RestoreMaterialLook(Engine, Paint, {{"Roughness", Before["Roughness"]}}).has_value());
        CHECK(runtime::CaptureUnsavedMaterials(Engine).Contains(Paint));
        REQUIRE(agent::SaveMaterial(Engine, Paint).has_value());
        std::ifstream File(KitFolder / "paint.material.json");
        const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
        CHECK(test::ValueOf(core::Json::Parse(Text)) == core::Json{{"Roughness", Before["Roughness"]}});
    }
    SECTION("a key changed in the file since the last save stays") {
        constexpr std::string_view Paint = "engine://models/toon_test_kit/paint.material.json";
        const std::filesystem::path Instance = KitFolder / "paint.material.json";
        std::ofstream(Instance) << R"({"Metallic": 0.5})";
        const asset::MaterialLease Lease =
            Engine.GetAssetManager().RegisterMemoryMaterial(Paint, asset::MaterialAssetData{});
        REQUIRE(agent::PatchMaterial(Engine, Paint, {{"Role", "Hair"}, {"Roughness", 0.25}}).has_value());
        REQUIRE(agent::SaveMaterial(Engine, Paint).has_value());
        std::ofstream(Instance) << R"({"Metallic": 1.0, "Role": "Hair", "Roughness": 0.75})";
        REQUIRE(agent::PatchMaterial(Engine, Paint, {{"Role", "Cloth"}}).has_value());
        REQUIRE(agent::SaveMaterial(Engine, Paint).has_value());
        std::ifstream File(Instance);
        const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
        CHECK(
            test::ValueOf(core::Json::Parse(Text)) ==
            core::Json{{"Metallic", 1.0}, {"Role", "Cloth"}, {"Roughness", 0.75}}
        );
    }
}
