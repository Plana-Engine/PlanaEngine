#pragma once

// Where the renderer's SPIR-V comes from. Development builds compile the Slang sources (ShaderLoaderSlang.cpp);
// PLANA_SHIPPING builds have no shader compiler and read the files render::CookShaders wrote (ShaderLoaderCooked.cpp).
// engine/render/CMakeLists.txt builds exactly one of the two.

#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <vector>

#include "RendererPipelines.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::render {

// The file a recipe is cooked to, below the cooked shader folder ('<shader folder>/cooked/').
[[nodiscard]] inline std::string CookedShaderFileName(const ShaderRecipe& Recipe) {
    return std::format("{}.{}.{}.spv", Recipe.ModuleName, Recipe.EntryPoint, core::EnumName(Recipe.Stage));
}

class ShaderLoader {
public:
    ShaderLoader();
    ~ShaderLoader();

    ShaderLoader(const ShaderLoader&) = delete;
    ShaderLoader& operator=(const ShaderLoader&) = delete;

    // ConfiguredDirectory: RendererConfig::ShaderSearchDirectory; empty finds the engine's own shader folder.
    [[nodiscard]] bool Initialize(const std::string& ConfiguredDirectory);
    void Shutdown();

    // The SPIR-V of one recipe, whose entry point is named Recipe.EntryPoint; empty (and OutDiagnostics says why) when
    // it cannot be had.
    [[nodiscard]] std::vector<u32> Load(const ShaderRecipe& Recipe, std::string& OutDiagnostics);

    // The shader folder: Slang sources (development) or the cooked folder's parent (shipping), with the shader data
    // files next to them (TonyMcMapface.dds). Empty before Initialize.
    [[nodiscard]] const std::filesystem::path& GetShaderDirectory() const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
