#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/world/Components.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/MaterialCooker.h"
#endif

namespace {

void WriteTextFile(const std::filesystem::path& FilePath, std::string_view Text) {
    std::error_code Ec;
    std::filesystem::create_directories(FilePath.parent_path(), Ec);
    std::ofstream Output(FilePath, std::ios::binary | std::ios::trunc);
    REQUIRE(Output.is_open());
    Output << Text;
}

}  // namespace

TEST_CASE("MaterialOverrideComponent ShaderParams round-trips through reflection JSON", "[world][render]") {
    using namespace plana;

    const core::TypeDescriptor& Type = world::MaterialOverrideComponent::DescribeType();

    world::MaterialOverrideComponent DefaultValue{};
    CHECK(DefaultValue.ShaderParams == core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});

    world::MaterialOverrideComponent CustomValue{};
    CustomValue.ShaderParams = core::Vec4{1.5f, 0.25f, 3.0f, 0.75f};
    const core::Json CustomJson = Type.ToJson(&CustomValue, core::FieldFilter::Saved);
    REQUIRE(CustomJson.Contains("shader_params"));

    world::MaterialOverrideComponent Restored{};
    REQUIRE(Type.PatchFromJson(&Restored, CustomJson, core::FieldFilter::All));
    CHECK(Restored.ShaderParams.x == Catch::Approx(1.5f));
    CHECK(Restored.ShaderParams.y == Catch::Approx(0.25f));
    CHECK(Restored.ShaderParams.z == Catch::Approx(3.0f));
    CHECK(Restored.ShaderParams.w == Catch::Approx(0.75f));
}

#if defined(PLANA_HAS_COOKER)
TEST_CASE(
    "MaterialCooker cooks standalone and inherited .material.json into loadable Material assets",
    "[cooker][asset]"
) {
    using namespace plana;

    CHECK(cooker::IsMaterialInstanceFileName("neon_block.material.json"));
    CHECK(cooker::IsMaterialInstanceFileName("NEON.MATERIAL.JSON"));
    CHECK_FALSE(cooker::IsMaterialInstanceFileName(".material.json"));
    CHECK_FALSE(cooker::IsMaterialInstanceFileName("neon.json"));

    test::ScopedTemporaryDirectory Temporary("material_cooker_roundtrip");
    const std::filesystem::path ContentRoot = Temporary.Path / "content";
    const std::filesystem::path CookedDirectory = ContentRoot / "cooked";
    const std::filesystem::path BasePath = ContentRoot / "materials" / "neon_base.material.json";
    const std::filesystem::path CyanPath = ContentRoot / "materials" / "neon_cyan.material.json";

    WriteTextFile(
        BasePath,
        R"({
            "schema_version": 1,
            "base_color": [0.2, 0.2, 0.2, 1.0],
            "emissive_nits": [0.1, 0.1, 0.1],
            "metallic": 0.15,
            "roughness": 0.35,
            "alpha_mode": "Opaque",
            "double_sided": true,
            "shading_model": "LitPbr",
            "albedo_texture": "game://textures/crystal",
            "custom_shader": "game://shaders/NeonBlock.slang"
        })"
    );
    WriteTextFile(
        CyanPath,
        R"({
            "parent": "game://materials/neon_base.material.json",
            "base_color": [0.0, 0.9, 1.0, 0.85],
            "emissive_nits": [0.0, 1.8, 2.4],
            "alpha_mode": "Blend"
        })"
    );

    const core::Result<cooker::MaterialCookSummary> Cooked = cooker::CookMaterialFile(
        platform::PathToUtf8(CyanPath),
        platform::PathToUtf8(CookedDirectory),
        cooker::MaterialCookOptions{.LogicalKey = "engine://materials/neon_cyan"}
    );
    REQUIRE(Cooked);
    CHECK(Cooked->LogicalKey == "engine://materials/neon_cyan");
    CHECK(Cooked->CustomShaderPath == "game://shaders/NeonBlock.slang");
    CHECK_FALSE(Cooked->SkippedUpToDate);

    // Re-cooking identical input hits the content-addressed cache.
    const core::Result<cooker::MaterialCookSummary> Recooked = cooker::CookMaterialFile(
        platform::PathToUtf8(CyanPath),
        platform::PathToUtf8(CookedDirectory),
        cooker::MaterialCookOptions{.LogicalKey = "engine://materials/neon_cyan"}
    );
    REQUIRE(Recooked);
    CHECK(Recooked->SkippedUpToDate);

    const std::filesystem::path GameMaterials = Temporary.Path / "games" / "sample" / "content" / "materials";
    WriteTextFile(GameMaterials / "neon_base.material.json", R"({"custom_shader": "game://shaders/Other.slang"})");
    WriteTextFile(
        GameMaterials / "neon_game.material.json",
        R"({"parent": "engine://materials/neon_base.material.json"})"
    );
    const core::Result<cooker::MaterialCookSummary> FromEngineParent = cooker::CookMaterialFile(
        platform::PathToUtf8(GameMaterials / "neon_game.material.json"),
        platform::PathToUtf8(Temporary.Path / "game_cooked"),
        cooker::MaterialCookOptions{.LogicalKey = "game://materials/neon_game"}
    );
    REQUIRE(FromEngineParent);
    CHECK(FromEngineParent->CustomShaderPath == "game://shaders/NeonBlock.slang");

    platform::VirtualFileSystem Vfs;
    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = platform::PathToUtf8(ContentRoot);
    Vfs.Initialize(VfsConfig);
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const asset::MaterialLease Lease = Assets.LoadMaterialSync("engine://materials/neon_cyan");
    REQUIRE(Lease.HoldsSlot());
    const asset::MaterialAssetPtr Loaded = Assets.GetMaterial(Lease.Get());
    REQUIRE(Loaded != nullptr);

    // Overridden by child
    CHECK(Loaded->Description.BaseColorFactor[0] == Catch::Approx(0.0f));
    CHECK(Loaded->Description.BaseColorFactor[1] == Catch::Approx(0.9f));
    CHECK(Loaded->Description.BaseColorFactor[2] == Catch::Approx(1.0f));
    CHECK(Loaded->Description.BaseColorFactor[3] == Catch::Approx(0.85f));
    CHECK(Loaded->Description.EmissiveNits[1] == Catch::Approx(1.8f));
    CHECK(Loaded->Description.EmissiveNits[2] == Catch::Approx(2.4f));
    CHECK(Loaded->Description.AlphaMode == asset::MaterialAlphaMode::Blend);

    // Inherited from parent
    CHECK(Loaded->Description.MetallicFactor == Catch::Approx(0.15f));
    CHECK(Loaded->Description.RoughnessFactor == Catch::Approx(0.35f));
    CHECK(Loaded->Description.DoubleSided == 1u);
    CHECK(Loaded->Description.ShadingModel == asset::ShadingModelId::LitPbr);
    CHECK(Loaded->TexturePaths[asset::MaterialTextureSlot::Albedo] == "game://textures/crystal");
    CHECK(Loaded->CustomShaderPath == "game://shaders/NeonBlock.slang");

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
}

TEST_CASE("Every texture slot of a material file reaches the loaded material", "[cooker][asset]") {
    using namespace plana;
    using asset::MaterialTextureSlot;

    test::ScopedTemporaryDirectory Temporary("material_texture_slots");
    const auto PathOf = [](MaterialTextureSlot Slot) {
        return std::format("game://textures/{}.png", asset::GetMaterialTextureSlotName(Slot));
    };
    core::Json Material = core::Json::MakeObject();
    for (const MaterialTextureSlot Slot : core::EnumValues<MaterialTextureSlot>) {
        Material[std::format("{}_texture", asset::GetMaterialTextureSlotName(Slot))] = PathOf(Slot);
    }
    const std::filesystem::path File = Temporary.Path / "all_slots.material.json";
    WriteTextFile(File, core::ToCompactJsonText(Material));
    REQUIRE(
        cooker::CookMaterialFile(
            platform::PathToUtf8(File),
            platform::PathToUtf8(Temporary.Path / "cooked"),
            cooker::MaterialCookOptions{.LogicalKey = "engine://materials/all_slots"}
        )
    );

    platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.CustomContentRoot = platform::PathToUtf8(Temporary.Path)});
    core::JobSystem Jobs;
    Jobs.Initialize(1);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));
    const asset::MaterialLease Lease = Assets.LoadMaterialSync("engine://materials/all_slots");
    const asset::MaterialAssetPtr Loaded = Assets.GetMaterial(Lease.Get());
    REQUIRE(Loaded != nullptr);
    for (const MaterialTextureSlot Slot : core::EnumValues<MaterialTextureSlot>) {
        CHECK(Loaded->TexturePaths[Slot] == PathOf(Slot));
    }
    Assets.Shutdown();
}

TEST_CASE("MaterialCooker rejects unknown keys, bad paths, and circular parent chains", "[cooker]") {
    using namespace plana;

    test::ScopedTemporaryDirectory Temporary("material_cooker_errors");
    const std::filesystem::path CookedDirectory = Temporary.Path / "cooked";

    SECTION("unknown key") {
        const std::filesystem::path File = Temporary.Path / "bad_key.material.json";
        WriteTextFile(File, R"({"not_a_real_field": 123})");
        const auto Result = cooker::CookMaterialFile(platform::PathToUtf8(File), platform::PathToUtf8(CookedDirectory));
        REQUIRE_FALSE(Result);
        CHECK(Result.error().Message.find("unknown key") != std::string::npos);
    }

    SECTION("invalid custom_shader extension") {
        const std::filesystem::path File = Temporary.Path / "bad_shader.material.json";
        WriteTextFile(File, R"({"custom_shader": "game://shaders/Neon.glsl"})");
        const auto Result = cooker::CookMaterialFile(platform::PathToUtf8(File), platform::PathToUtf8(CookedDirectory));
        REQUIRE_FALSE(Result);
        CHECK(Result.error().Message.find(".slang") != std::string::npos);
    }

    SECTION("custom_shader extension in capitals, which no shader lookup would find") {
        const std::filesystem::path File = Temporary.Path / "loud_shader.material.json";
        WriteTextFile(File, R"({"custom_shader": "game://shaders/Neon.SLANG"})");
        const auto Result = cooker::CookMaterialFile(platform::PathToUtf8(File), platform::PathToUtf8(CookedDirectory));
        REQUIRE_FALSE(Result);
        CHECK(Result.error().Message.find(".slang") != std::string::npos);
    }

    SECTION("circular parent reference") {
        const std::filesystem::path PathA = Temporary.Path / "a.material.json";
        const std::filesystem::path PathB = Temporary.Path / "b.material.json";
        WriteTextFile(PathA, R"({"parent": "b.material.json"})");
        WriteTextFile(PathB, R"({"parent": "a.material.json"})");
        const auto Result =
            cooker::CookMaterialFile(platform::PathToUtf8(PathA), platform::PathToUtf8(CookedDirectory));
        REQUIRE_FALSE(Result);
        CHECK(Result.error().Message.find("Circular") != std::string::npos);
    }

    SECTION("malformed json, non-object, schema version, and scalar/path validation") {
        const auto ExpectError = [&](std::string_view Name, std::string_view Content, std::string_view Substring) {
            const std::filesystem::path File = Temporary.Path / std::string(Name);
            WriteTextFile(File, Content);
            const auto Result =
                cooker::CookMaterialFile(platform::PathToUtf8(File), platform::PathToUtf8(CookedDirectory));
            REQUIRE_FALSE(Result);
            CHECK(Result.error().Message.find(Substring) != std::string::npos);
        };

        ExpectError("broken.material.json", "{not valid json", "Invalid JSON");
        ExpectError("array.material.json", "[1, 2, 3]", "JSON object");
        ExpectError("bad_schema.material.json", R"({"schema_version": 99})", "schema_version");
        ExpectError("bad_color.material.json", R"({"base_color": [1.0, 2.0]})", "3 to 4");
        ExpectError("bad_alpha.material.json", R"({"alpha_mode": "Translucent"})", "Opaque, Mask or Blend");
        ExpectError("bad_tex.material.json", R"({"albedo_texture": "textures/no_root"})", "engine://");
        ExpectError("no_root_shader.material.json", R"({"custom_shader": "shaders/Neon.slang"})", "engine://");
        ExpectError("traversal_shader.material.json", R"({"custom_shader": "game://shaders/../Neon.slang"})", "..");
        ExpectError("bad_parent_type.material.json", R"({"parent": 42})", "'parent'");
        ExpectError("empty_parent.material.json", R"({"parent": ""})", "empty");
        ExpectError("backslash_parent.material.json", R"({"parent": "a\\b.material.json"})", "forward slashes");
        ExpectError("traversal_parent.material.json", R"({"parent": "game://../evil"})", "..");
        ExpectError("outside_content.material.json", R"({"parent": "game://materials/base"})", "content/");
        ExpectError("missing_parent.material.json", R"({"parent": "does_not_exist.material.json"})", "Cannot open");

        const auto MissingFile = cooker::CookMaterialFile(
            platform::PathToUtf8(Temporary.Path / "missing.material.json"),
            platform::PathToUtf8(CookedDirectory)
        );
        REQUIRE_FALSE(MissingFile);

        const std::filesystem::path ValidMask = Temporary.Path / "mask.material.json";
        WriteTextFile(ValidMask, R"({"alpha_mode": "Mask", "albedo_texture": "", "custom_shader": ""})");
        const auto BadPrefix = cooker::CookMaterialFile(
            platform::PathToUtf8(ValidMask),
            platform::PathToUtf8(CookedDirectory),
            cooker::MaterialCookOptions{.LogicalKey = "materials/no_root"}
        );
        REQUIRE_FALSE(BadPrefix);
        REQUIRE(cooker::CookMaterialFile(platform::PathToUtf8(ValidMask), platform::PathToUtf8(CookedDirectory)));
    }
}

TEST_CASE("RunCookerCli cooks .material.json in text, cached, json, and error modes", "[cooker]") {
    using namespace plana;

    test::ScopedTemporaryDirectory Temporary("material_cooker_cli");
    const std::filesystem::path MaterialFile = Temporary.Path / "cli_mat.material.json";
    const std::filesystem::path BrokenFile = Temporary.Path / "broken.material.json";
    const std::filesystem::path CookedDirectory = Temporary.Path / "cooked";
    WriteTextFile(MaterialFile, R"({"base_color": [0.2, 0.4, 0.6, 1.0], "roughness": 0.5})");
    WriteTextFile(BrokenFile, R"({"unknown_cli_key": 1})");

    const std::string MaterialPath = platform::PathToUtf8(MaterialFile);
    const std::string BrokenPath = platform::PathToUtf8(BrokenFile);
    const std::string OutputPath = platform::PathToUtf8(CookedDirectory);

    const std::array<std::string_view, 6> FirstRun{
        "--input",
        MaterialPath,
        "--output",
        OutputPath,
        "--prefix",
        "game://materials/cli_mat",
    };
    CHECK(cooker::RunCookerCli(FirstRun) == 0);
    CHECK(cooker::RunCookerCli(FirstRun) == 0);

    const std::array<std::string_view, 7> JsonRun{
        "--input",
        MaterialPath,
        "--output",
        OutputPath,
        "--prefix",
        "game://materials/cli_mat",
        "--json",
    };
    CHECK(cooker::RunCookerCli(JsonRun) == 0);

    const std::array<std::string_view, 4> ErrorRun{
        "--input",
        BrokenPath,
        "--output",
        OutputPath,
    };
    CHECK(cooker::RunCookerCli(ErrorRun) == 1);
}
#endif
