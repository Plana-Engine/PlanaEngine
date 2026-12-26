#pragma once

#include <array>
#include <filesystem>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "RendererPipelines.h"
#include "plana/core/AsciiText.h"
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

// Every function that a custom surface shader is compiled for; each becomes one cooked file.
inline constexpr auto CustomSurfaceEntryPoints = std::to_array<std::string_view>({
    "FragmentMain",
    "FragmentMainWithoutToon",
    "FragmentMainTransparent",
    "FragmentMainDepthOnly",
    "FragmentMainNormalRoughness",
    "FragmentMainGlassNormalRoughness",
});

// Keeps the whole content path, so that no two shaders share a file:
// game://shaders/wave.slang -> custom/game/shaders/wave.slang.FragmentMain.Fragment.spv
[[nodiscard]] inline std::string CookedCustomShaderFileName(
    std::string_view CustomShaderPath,
    std::string_view EntryPoint
) {
    const usize Scheme = CustomShaderPath.find("://");
    return std::format(
        "custom/{}/{}.{}.Fragment.spv",
        CustomShaderPath.substr(0, Scheme),
        CustomShaderPath.substr(Scheme + 3u),
        EntryPoint
    );
}

// By their content paths, each in the order of CustomSurfaceEntryPoints.
using LoadedCustomSurfaces = std::map<std::string, std::vector<core::Result<LoadedShader>>, std::less<>>;

// Loads for one thread at a time, which may be another one than Inspect() is called on.
class ShaderLoader {
public:
    ShaderLoader();
    ~ShaderLoader();

    ShaderLoader(const ShaderLoader&) = delete;
    ShaderLoader& operator=(const ShaderLoader&) = delete;

    [[nodiscard]] core::Result<void> Initialize(
        const std::string& ConfiguredDirectory,
        const platform::VirtualFileSystem* Files
    );
    void Shutdown();

    // In the order of the recipes.
    [[nodiscard]] std::vector<core::Result<LoadedShader>> Load(std::span<const ShaderRecipe> Recipes);

    [[nodiscard]] LoadedCustomSurfaces LoadCustomSurfaces(std::span<const std::string> CustomShaderPaths);

    [[nodiscard]] core::Result<std::vector<u8>> ReadDataFile(std::string_view FileName) const;

    [[nodiscard]] const std::filesystem::path& GetShaderDirectory() const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
