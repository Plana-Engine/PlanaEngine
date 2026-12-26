#include <atomic>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ShaderLoader.h"
#include "plana/core/ByteIo.h"
#include "plana/platform/FileSystem.h"

namespace plana::render {

struct ShaderLoader::ImplState {
    const platform::VirtualFileSystem* Files = nullptr;
    std::filesystem::path NoShaderDirectory;
    // Inspect() reads it while another thread loads.
    std::atomic<u64> LoadedCount = 0;
};

ShaderLoader::ShaderLoader()
    : Impl(std::make_unique<ImplState>()) {}

ShaderLoader::~ShaderLoader() = default;

core::Result<void> ShaderLoader::Initialize(
    const std::string& ConfiguredDirectory,
    const platform::VirtualFileSystem* Files
) {
    if (!ConfiguredDirectory.empty()) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "shipping builds read their shaders from 'shader://cooked/', not from the folder '{}'",
                ConfiguredDirectory
            )
        );
    }
    if (Files == nullptr || Files->ListFiles("shader://cooked", ".spv").empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            "no cooked shaders in 'shader://cooked/' (the game's .pak, or <executable dir>/shaders/cooked made with "
            "`plana --cook-shaders <folder>`)"
        );
    }
    Impl->Files = Files;
    return {};
}

void ShaderLoader::Shutdown() {}

namespace {

[[nodiscard]] core::Result<LoadedShader> ReadCookedShader(
    const platform::VirtualFileSystem& Files,
    std::string_view FileName
) {
    const std::string LogicalPath = std::format("shader://cooked/{}", FileName);
    const core::Result<std::vector<u8>> Bytes = Files.ReadBytes(LogicalPath);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    LoadedShader Shader;
    if (Bytes->empty() || !core::ReadPodArray(*Bytes, Shader.Spirv)) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' is not SPIR-V", LogicalPath));
    }
    return Shader;
}

}  // namespace

std::vector<core::Result<LoadedShader>> ShaderLoader::Load(std::span<const ShaderRecipe> Recipes) {
    std::vector<core::Result<LoadedShader>> Shaders;
    Shaders.reserve(Recipes.size());
    for (const ShaderRecipe& Recipe : Recipes) {
        Shaders.push_back(ReadCookedShader(*Impl->Files, CookedShaderFileName(Recipe)));
    }
    Impl->LoadedCount += Shaders.size();
    return Shaders;
}

LoadedCustomSurfaces ShaderLoader::LoadCustomSurfaces(std::span<const std::string> CustomShaderPaths) {
    LoadedCustomSurfaces Surfaces;
    for (const std::string& Path : CustomShaderPaths) {
        std::vector<core::Result<LoadedShader>> Shaders;
        for (const std::string_view EntryPoint : CustomSurfaceEntryPoints) {
            Shaders.push_back(ReadCookedShader(*Impl->Files, CookedCustomShaderFileName(Path, EntryPoint)));
        }
        Impl->LoadedCount += Shaders.size();
        Surfaces.insert_or_assign(Path, std::move(Shaders));
    }
    return Surfaces;
}

core::Result<std::vector<u8>> ShaderLoader::ReadDataFile(std::string_view FileName) const {
    return Impl->Files->ReadBytes(std::format("shader://{}", FileName));
}

const std::filesystem::path& ShaderLoader::GetShaderDirectory() const noexcept {
    return Impl->NoShaderDirectory;
}

core::Json ShaderLoader::Inspect() const {
    return core::Json{
        {"source", "cooked"},
        {"loaded_count", Impl->LoadedCount.load()},
    };
}

}  // namespace plana::render
