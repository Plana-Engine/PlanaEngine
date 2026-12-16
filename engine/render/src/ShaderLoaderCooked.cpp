// PLANA_SHIPPING builds: the renderer's shaders are the SPIR-V files render::CookShaders wrote, read from
// '<shader folder>/cooked/'; nothing compiles shaders at run time (ShaderLoader.h).

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "ShaderLoader.h"
#include "plana/core/ByteIo.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"

namespace plana::render {

struct ShaderLoader::ImplState {
    std::filesystem::path ShaderDirectory;
    u32 LoadedCount = 0;
};

ShaderLoader::ShaderLoader()
    : Impl(std::make_unique<ImplState>()) {}

ShaderLoader::~ShaderLoader() = default;

core::Result<void> ShaderLoader::Initialize(const std::string& ConfiguredDirectory) {
    Impl->ShaderDirectory = ConfiguredDirectory.empty()
        ? platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory()) / "shaders"
        : platform::Utf8ToPath(ConfiguredDirectory);
    std::error_code Ec;
    if (!std::filesystem::is_directory(Impl->ShaderDirectory / "cooked", Ec)) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "no cooked shaders in '{}' (make them with `plana --cook-shaders <folder>`)",
                platform::PathToUtf8(Impl->ShaderDirectory / "cooked")
            )
        );
    }
    return {};
}

void ShaderLoader::Shutdown() {}

std::vector<u32> ShaderLoader::Load(const ShaderRecipe& Recipe, std::string& OutDiagnostics) {
    const std::filesystem::path FilePath = Impl->ShaderDirectory / "cooked" / CookedShaderFileName(Recipe);
    std::ifstream File(FilePath, std::ios::binary);
    const std::vector<u8> Bytes((std::istreambuf_iterator<char>(File)), std::istreambuf_iterator<char>());
    std::vector<u32> Spirv;
    if (Bytes.empty() || !core::ReadPodArray(Bytes, Spirv)) {
        OutDiagnostics = std::format("'{}' is missing or not SPIR-V", platform::PathToUtf8(FilePath));
        return {};
    }
    ++Impl->LoadedCount;
    return Spirv;
}

const std::filesystem::path& ShaderLoader::GetShaderDirectory() const noexcept {
    return Impl->ShaderDirectory;
}

core::Json ShaderLoader::Inspect() const {
    return core::Json{
        {"source", "cooked"},
        {"loaded_count", Impl->LoadedCount},
    };
}

}  // namespace plana::render
