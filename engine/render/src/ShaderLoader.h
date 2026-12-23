#pragma once

#include <array>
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

// Every function that a custom surface shader is compiled for; each becomes one cooked file.
inline constexpr auto CustomSurfaceEntryPoints = std::to_array<std::string_view>({
    "FragmentMain",
    "FragmentMainWithoutToon",
    "FragmentMainTransparent",
    "FragmentMainNormalRoughness",
    "FragmentMainGlassNormalRoughness",
});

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

    [[nodiscard]] core::Result<void> Initialize(
        const std::string& ConfiguredDirectory,
        const platform::VirtualFileSystem* Files
    );
    void Shutdown();

    [[nodiscard]] std::vector<u32> Load(const ShaderRecipe& Recipe, std::string& OutDiagnostics);

    [[nodiscard]] std::vector<u32> LoadCustomSurface(
        std::string_view CustomShaderPath,
        std::string_view EntryPoint,
        std::string& OutDiagnostics
    );

    [[nodiscard]] std::vector<u8> ReadDataFile(std::string_view FileName) const;

    [[nodiscard]] const std::filesystem::path& GetShaderDirectory() const noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    struct ImplState;
    std::unique_ptr<ImplState> Impl;
};

}  // namespace plana::render
