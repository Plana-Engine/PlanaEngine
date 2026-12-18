#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/world/Components.h"

#if defined(PLANA_HAS_COOKER)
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
    const core::Json CustomJson = Type.ToJson(&CustomValue);
    REQUIRE(CustomJson.Contains("shader_params"));

    world::MaterialOverrideComponent Restored{};
    REQUIRE(Type.PatchFromJson(&Restored, CustomJson));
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
            "emissive": [0.1, 0.1, 0.1],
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
            "parent": "game://materials/neon_base",
            "base_color": [0.0, 0.9, 1.0, 0.85],
            "emissive": [0.0, 1.8, 2.4],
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

    platform::VirtualFileSystem Vfs;
    platform::VfsConfig VfsConfig{};
    VfsConfig.CustomContentRoot = platform::PathToUtf8(ContentRoot);
    REQUIRE(Vfs.Initialize(VfsConfig));
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs, "cooked/asset_manifest.json"));

    const asset::MaterialLease Lease = Assets.LoadMaterialSync("engine://materials/neon_cyan");
    REQUIRE(Lease.IsValid());
    const asset::MaterialAssetPtr Loaded = Assets.GetMaterial(Lease);
    REQUIRE(Loaded != nullptr);

    // Overridden by child
    CHECK(Loaded->Description.BaseColorFactor[0] == Catch::Approx(0.0f));
    CHECK(Loaded->Description.BaseColorFactor[1] == Catch::Approx(0.9f));
    CHECK(Loaded->Description.BaseColorFactor[2] == Catch::Approx(1.0f));
    CHECK(Loaded->Description.BaseColorFactor[3] == Catch::Approx(0.85f));
    CHECK(Loaded->Description.EmissiveFactor[1] == Catch::Approx(1.8f));
    CHECK(Loaded->Description.EmissiveFactor[2] == Catch::Approx(2.4f));
    CHECK(Loaded->Description.AlphaMode == asset::MaterialAlphaMode::Blend);

    // Inherited from parent
    CHECK(Loaded->Description.MetallicFactor == Catch::Approx(0.15f));
    CHECK(Loaded->Description.RoughnessFactor == Catch::Approx(0.35f));
    CHECK(Loaded->Description.DoubleSided == 1u);
    CHECK(Loaded->Description.ShadingModel == asset::ShadingModelId::LitPbr);
    CHECK(Loaded->AlbedoTexturePath == "game://textures/crystal");
    CHECK(Loaded->CustomShaderPath == "game://shaders/NeonBlock.slang");

    Assets.Shutdown();
    Jobs.Shutdown();
    Vfs.Shutdown();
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
}
#endif
