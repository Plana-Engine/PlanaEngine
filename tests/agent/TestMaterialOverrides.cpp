#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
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

}  // namespace

TEST_CASE("material_inspect / material_patch / material_reset override cooked looks live", "[agent][material]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const runtime::RuntimeConfig Config = MakeCharacterSceneConfig();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    std::string Error;

    // 1. A model name lists the materials its meshes use, in the cook.json vocabulary.
    core::Json Listed;
    REQUIRE(agent::InspectMaterials(Engine, "engine://models/toon_test_kit", Listed, Error));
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
    core::Json Patched;
    REQUIRE(
        agent::PatchMaterial(
            Engine,
            "engine://models/toon_test_kit/mat_5",
            {{"role", "Hair"}, {"toon_params", core::Json::MakeArray({0.5})}},
            Patched,
            Error
        )
    );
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
    REQUIRE(agent::PatchMaterial(Engine, "engine://models/toon_test_kit/mat_5", {{"outline", false}}, Patched, Error));
    CHECK(Patched["values"]["role"] == "Hair");
    CHECK(Patched["values"]["outline"] == false);

    // 3. Bad input changes nothing.
    CHECK_FALSE(
        agent::PatchMaterial(
            Engine,
            "engine://models/toon_test_kit/mat_5",
            {{"base_color", core::Json::MakeArray({1.0})}},
            Patched,
            Error
        )
    );
    CHECK_FALSE(
        agent::PatchMaterial(Engine, "engine://models/toon_test_kit/mat_5", {{"role", "Tail"}}, Patched, Error)
    );
    CHECK_FALSE(
        agent::PatchMaterial(
            Engine,
            "engine://models/toon_test_kit/mat_5",
            {{"toon_params", {1, 2, 3, 4, 5}}},
            Patched,
            Error
        )
    );
    CHECK_FALSE(
        agent::PatchMaterial(Engine, "engine://models/toon_test_kit/no_such_mat", {{"role", "Hair"}}, Patched, Error)
    );
    REQUIRE(agent::InspectMaterials(Engine, "engine://models/toon_test_kit/mat_5", Listed, Error));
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
