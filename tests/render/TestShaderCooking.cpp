#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "RendererPipelines.h"
#include "ShaderLoader.h"
#include "TestTemporaryPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/ShaderCooking.h"

namespace {

[[nodiscard]] std::string MakeEmissiveSurface(plana::u32 Strength) {
    return std::format(
        R"(import SurfaceMaterial;
public struct CustomSurface : ISurfaceMaterial {{
    public __init() {{}}
    public SurfaceEvaluationOutput EvaluateSurface(SurfaceEvaluationInput Input) {{
        SurfaceEvaluationOutput Out = DefaultSurfaceMaterial().EvaluateSurface(Input);
        Out.EmissiveNits += float3({}.0, 0.0, 0.0);
        return Out;
    }}
}};
)",
        Strength
    );
}

}  // namespace

TEST_CASE("Cooking writes one SPIR-V file for every shader the renderer loads", "[render][shaders][slow]") {
    const std::filesystem::path Output = plana::test::MakeUniqueTemporaryPath("plana_cooked_shaders");
    std::error_code Ec;
    std::filesystem::remove_all(Output, Ec);

    plana::platform::VirtualFileSystem EngineFiles;
    EngineFiles.Initialize(plana::platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    const plana::core::Result<plana::u32> Cooked = plana::render::CookShaders(Output.generic_string(), EngineFiles);
    REQUIRE(Cooked);

    const plana::render::PipelineRegistry Recipes;
    const std::filesystem::path CustomShaders = std::filesystem::path(PLANA_TEST_CONTENT_DIR) / "shaders";
    std::set<std::string> FileNames;
    for (const plana::render::ShaderRecipe& Recipe : Recipes.GetShaderRecipes()) {
        FileNames.insert(plana::render::CookedShaderFileName(Recipe));
    }
    const plana::usize RecipeFileCount = FileNames.size();
    for (const auto& Entry : std::filesystem::recursive_directory_iterator(CustomShaders)) {
        if (Entry.path().extension() == ".slang") {
            const std::string LogicalPath =
                "engine://shaders/" + std::filesystem::relative(Entry.path(), CustomShaders).generic_string();
            for (const std::string_view EntryPoint : plana::render::CustomSurfaceEntryPoints) {
                FileNames.insert(plana::render::CookedCustomShaderFileName(LogicalPath, EntryPoint));
            }
        }
    }
    CHECK(*Cooked == Recipes.GetShaderRecipes().size() + FileNames.size() - RecipeFileCount);
    for (const std::string& FileName : FileNames) {
        INFO(FileName);
        std::ifstream File(Output / FileName, std::ios::binary);
        const std::vector<plana::u8> Bytes((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
        constexpr plana::u32 SpirvMagic = 0x07230203u;
        CHECK(plana::core::ReadPod<plana::u32>(Bytes) == std::optional{SpirvMagic});
        CHECK(Bytes.size() % sizeof(plana::u32) == 0u);
    }
    const auto IsFile = [](const std::filesystem::directory_entry& Entry) {
        return Entry.is_regular_file();
    };
    CHECK(
        static_cast<plana::usize>(
            std::ranges::count_if(std::filesystem::recursive_directory_iterator(Output), IsFile)
        ) == FileNames.size()
    );

    std::filesystem::remove_all(Output, Ec);
}

TEST_CASE("Cooking keeps every custom shader a game can name apart and finds it again", "[render][shaders][slow]") {
    const plana::test::ScopedTemporaryDirectory Tree("plana_cooked_custom_shaders");
    const std::filesystem::path EngineContent = Tree.Path / "engine_content";
    const std::filesystem::path GameContent = Tree.Path / "game_content";
    const std::filesystem::path EngineShaderFolder = std::filesystem::path(PLANA_TEST_CONTENT_DIR) / "shaders";
    std::filesystem::create_directories(EngineContent);
    std::filesystem::copy(EngineShaderFolder, EngineContent / "shaders", std::filesystem::copy_options::recursive);
    // Every shader is a different surface, so a file written over another one shows.
    const std::vector<std::string> Packaged{
        "engine://shaders/water.slang",
        "game://shaders/water.slang",
        "game://shaders/물.slang",
        "game://shaders/불.slang",
        "game://shaders/a/b.slang",
        "game://shaders/a_b.slang",
        "game://materials/beside_its_material.slang",
    };
    const std::vector<std::string> LeftOut{"engine://editor/preview.slang", "engine://local/mine.slang"};
    plana::u32 Strength = 1;
    for (const std::vector<std::string>* const Paths : {&Packaged, &LeftOut}) {
        for (const std::string& Path : *Paths) {
            const std::filesystem::path& Root = Path.starts_with("game://") ? GameContent : EngineContent;
            const std::filesystem::path File = Root / plana::platform::Utf8ToPath(Path.substr(Path.find("://") + 3u));
            std::filesystem::create_directories(File.parent_path());
            std::ofstream(File, std::ios::binary) << MakeEmissiveSurface(Strength++);
        }
    }
    plana::platform::VirtualFileSystem Files;
    Files.Initialize(
        plana::platform::VfsConfig{
            .CustomContentRoot = plana::platform::PathToUtf8(EngineContent),
            .GameContentRoot = plana::platform::PathToUtf8(GameContent)
        }
    );

    const std::filesystem::path Output = Tree.Path / "cooked";
    REQUIRE(plana::render::CookShaders(plana::platform::PathToUtf8(Output), Files));

    plana::render::ShaderLoader Loader;
    REQUIRE(Loader.Initialize({}, &Files));
    const plana::render::LoadedCustomSurfaces Surfaces = Loader.LoadCustomSurfaces(Packaged);
    for (const std::string& Path : Packaged) {
        const std::vector<plana::core::Result<plana::render::LoadedShader>>& Loaded = Surfaces.at(Path);
        REQUIRE(Loaded.size() == plana::render::CustomSurfaceEntryPoints.size());
        for (plana::usize Index = 0; Index < Loaded.size(); ++Index) {
            const std::string_view EntryPoint = plana::render::CustomSurfaceEntryPoints[Index];
            CAPTURE(Path, EntryPoint);
            REQUIRE(Loaded[Index]);
            const std::vector<plana::u32>& FromSource = Loaded[Index]->Spirv;
            REQUIRE_FALSE(FromSource.empty());
            const plana::core::Result<std::vector<plana::u8>> Shipped = plana::platform::ReadFileBytes(
                Output / plana::platform::Utf8ToPath(plana::render::CookedCustomShaderFileName(Path, EntryPoint))
            );
            REQUIRE(Shipped);
            CHECK(std::ranges::equal(*Shipped, plana::core::BytesOfArray(FromSource)));
        }
    }
    Loader.Shutdown();

    const auto CountFiles = [](const std::filesystem::path& Folder, std::string_view Extension) {
        return static_cast<plana::usize>(std::ranges::count_if(
            std::filesystem::recursive_directory_iterator(Folder),
            [Extension](const std::filesystem::directory_entry& Entry) {
                return Entry.path().extension() == Extension;
            }
        ));
    };
    const plana::usize EngineShaders = CountFiles(EngineShaderFolder, ".slang");
    CHECK(
        CountFiles(Output / "custom", ".spv") ==
        (Packaged.size() + EngineShaders) * plana::render::CustomSurfaceEntryPoints.size()
    );
}

TEST_CASE("A custom surface shader that is missing or does not compile says why", "[render][shaders]") {
    const plana::test::ScopedTemporaryDirectory GameContent("plana_custom_surface_errors");
    std::error_code Ec;
    std::filesystem::create_directories(GameContent.Path / "shaders", Ec);
    {
        std::ofstream Broken(GameContent.Path / "shaders" / "Broken.slang", std::ios::binary);
        Broken << "this is not Slang";
    }

    const auto CheckAllFail =
        [](plana::render::ShaderLoader& Loader, const std::string& Path, std::string_view Reason) {
            const plana::render::LoadedCustomSurfaces Surfaces = Loader.LoadCustomSurfaces({&Path, 1});
            for (const plana::core::Result<plana::render::LoadedShader>& Shader : Surfaces.at(Path)) {
                REQUIRE_FALSE(Shader);
                CHECK_FALSE(Shader.error().Message.empty());
                CHECK(Shader.error().Message.contains(Reason));
            }
        };
    plana::render::ShaderLoader WithoutFiles;
    REQUIRE(WithoutFiles.Initialize({}, nullptr));
    CheckAllFail(WithoutFiles, "game://shaders/Broken.slang", "without a VirtualFileSystem");
    WithoutFiles.Shutdown();

    plana::platform::VirtualFileSystem Files;
    Files.Initialize(
        plana::platform::VfsConfig{
            .CustomContentRoot = PLANA_TEST_CONTENT_DIR,
            .GameContentRoot = GameContent.Path.string()
        }
    );
    plana::render::ShaderLoader Loader;
    REQUIRE(Loader.Initialize({}, &Files));
    CheckAllFail(Loader, "game://shaders/Missing.slang", "was not found");
    CheckAllFail(Loader, "game://shaders/Broken.slang", "");
    Loader.Shutdown();
}
