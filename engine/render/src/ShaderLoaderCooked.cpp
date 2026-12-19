// PLANA_SHIPPING builds: the renderer's shaders are the SPIR-V files render::CookShaders wrote, read from
// 'shader://cooked/' (the game's .pak, or '<executable dir>/shaders/cooked' of an unpackaged build); nothing compiles
// shaders at run time (ShaderLoader.h).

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
    u32 LoadedCount = 0;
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

std::vector<u32> ShaderLoader::Load(const ShaderRecipe& Recipe, std::string& OutDiagnostics) {
    const std::string LogicalPath = "shader://cooked/" + CookedShaderFileName(Recipe);
    const core::Result<std::vector<u8>> Bytes = Impl->Files->ReadBytes(LogicalPath);
    std::vector<u32> Spirv;
    if (!Bytes || Bytes->empty() || !core::ReadPodArray(*Bytes, Spirv)) {
        OutDiagnostics = std::format("'{}' is missing or not SPIR-V", LogicalPath);
        return {};
    }
    ++Impl->LoadedCount;
    return Spirv;
}

std::vector<u32> ShaderLoader::LoadCustomSurface(
    std::string_view CustomShaderPath,
    std::string_view EntryPoint,
    std::string& OutDiagnostics
) {
    const std::string LogicalPath = "shader://cooked/" + CookedCustomShaderFileName(CustomShaderPath, EntryPoint);
    const core::Result<std::vector<u8>> Bytes = Impl->Files->ReadBytes(LogicalPath);
    std::vector<u32> Spirv;
    if (!Bytes || Bytes->empty() || !core::ReadPodArray(*Bytes, Spirv)) {
        OutDiagnostics = std::format("'{}' is missing or not SPIR-V", LogicalPath);
        return {};
    }
    ++Impl->LoadedCount;
    return Spirv;
}

std::vector<u8> ShaderLoader::ReadDataFile(std::string_view FileName) const {
    core::Result<std::vector<u8>> Bytes = Impl->Files->ReadBytes(std::format("shader://{}", FileName));
    return Bytes ? std::move(*Bytes) : std::vector<u8>{};
}

const std::filesystem::path& ShaderLoader::GetShaderDirectory() const noexcept {
    return Impl->NoShaderDirectory;
}

core::Json ShaderLoader::Inspect() const {
    return core::Json{
        {"source", "cooked"},
        {"loaded_count", Impl->LoadedCount},
    };
}

}  // namespace plana::render
