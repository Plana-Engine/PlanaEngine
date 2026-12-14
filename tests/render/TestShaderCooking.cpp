#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <vector>

// Private renderer headers: the shader recipes and the cooked file names a shipping build reads.
#include "RendererPipelines.h"
#include "ShaderLoader.h"
#include "TestTemporaryPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Types.h"
#include "plana/render/ShaderCooking.h"

TEST_CASE("Cooking writes one SPIR-V file for every shader the renderer loads", "[render][shaders][slow]") {
    const std::filesystem::path Output = plana::test::MakeUniqueTemporaryPath("plana_cooked_shaders");
    std::error_code Ec;
    std::filesystem::remove_all(Output, Ec);

    const plana::core::Result<plana::u32> Cooked = plana::render::CookShaders(Output.generic_string());
    REQUIRE(Cooked);

    // Ray-query shaders are cooked too: the player's GPU decides at run time whether they are used.
    const plana::render::PipelineRegistry Recipes;
    std::set<std::string> FileNames;
    for (const plana::render::ShaderRecipe& Recipe : Recipes.GetShaderRecipes()) {
        FileNames.insert(plana::render::CookedShaderFileName(Recipe));
    }
    CHECK(*Cooked == Recipes.GetShaderRecipes().size());
    for (const std::string& FileName : FileNames) {
        INFO(FileName);
        std::ifstream File(Output / FileName, std::ios::binary);
        const std::vector<plana::u8> Bytes((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
        constexpr plana::u32 SpirvMagic = 0x07230203u;
        CHECK(plana::core::ReadPod<plana::u32>(Bytes) == std::optional{SpirvMagic});
        CHECK(Bytes.size() % sizeof(plana::u32) == 0u);
    }
    CHECK(
        static_cast<plana::usize>(std::distance(std::filesystem::directory_iterator(Output), {})) == FileNames.size()
    );

    std::filesystem::remove_all(Output, Ec);
}
