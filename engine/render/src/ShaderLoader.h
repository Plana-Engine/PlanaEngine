#pragma once

// Where the renderer's SPIR-V comes from. Development builds compile the Slang sources (ShaderLoaderSlang.cpp);
// PLANA_SHIPPING builds have no shader compiler and read the files render::CookShaders wrote (ShaderLoaderCooked.cpp).
// engine/render/CMakeLists.txt builds exactly one of the two.

#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "RendererPipelines.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::render {

[[nodiscard]] inline std::string CookedShaderFileName(const ShaderRecipe& Recipe) {
    return std::format("{}.{}.{}.spv", Recipe.ModuleName, Recipe.EntryPoint, core::EnumName(Recipe.Stage));
}

[[nodiscard]] inline std::string CookedCustomShaderFileName(
    std::string_view CustomShaderPath,
    std::string_view EntryPoint
) {
    std::string Sanitized;
    Sanitized.reserve(CustomShaderPath.size());
    for (const char Character : CustomShaderPath) {
        if ((Character >= 'a' && Character <= 'z') || (Character >= 'A' && Character <= 'Z') ||
            (Character >= '0' && Character <= '9') || Character == '_' || Character == '-') {
            Sanitized.push_back(Character);
        } else {
            Sanitized.push_back('_');
        }
    }
    return std::format("custom/{}.{}.Fragment.spv", Sanitized, EntryPoint);
}

class ShaderLoader {
public:
    ShaderLoader();
    ~ShaderLoader();

    ShaderLoader(const ShaderLoader&) = delete;
    ShaderLoader& operator=(const ShaderLoader&) = delete;

    // ConfiguredDirectory: the Slang source folder (development builds; empty finds the engine's own). Shipping builds
    // read 'shader://' through Files (the game's .pak, or '<executable dir>/shaders' of an unpackaged build) and refuse
    // a ConfiguredDirectory. Files may be null in development builds.
    [[nodiscard]] core::Result<void> Initialize(
        const std::string& ConfiguredDirectory,
        const platform::VirtualFileSystem* Files
    );
    void Shutdown();

    // The SPIR-V of one recipe, whose entry point is named Recipe.EntryPoint; empty (and OutDiagnostics says why) when
    // it cannot be had.
    [[nodiscard]] std::vector<u32> Load(const ShaderRecipe& Recipe, std::string& OutDiagnostics);

    // Compiles (development) or loads from shader://cooked/ (shipping) a custom ISurfaceMaterial fragment shader.
    // EntryPoint must be "FragmentMain" or "FragmentMainTransparent".
    [[nodiscard]] std::vector<u32> LoadCustomSurface(
        std::string_view CustomShaderPath,
        std::string_view EntryPoint,
        std::string& OutDiagnostics
    );

    // A shader data file that sits beside the shaders (TonyMcMapface.dds); empty when it cannot be read.
    [[nodiscard]] std::vector<u8> ReadDataFile(std::string_view FileName) const;

    // The Slang source folder of a development build; empty in shipping builds and before Initialize.
    [[nodiscard]] const std::filesystem::path& GetShaderDirectory() const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
