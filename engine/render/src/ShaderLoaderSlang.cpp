// Development builds: the renderer's shaders are compiled from the Slang sources (ShaderLoader.h).

#include <array>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

#include "ShaderLoader.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/ShaderCooking.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::render {

namespace {

// The Slang source folder: ConfiguredDirectory when it holds the sources, else the source tree's or the one staged
// next to the executable.
std::filesystem::path ResolveShaderDirectory(const std::string& ConfiguredDirectory) {
    std::error_code Ec;
    if (!ConfiguredDirectory.empty()) {
        const std::filesystem::path Direct(ConfiguredDirectory);
        if (std::filesystem::exists(Direct / "PbrLit.slang", Ec)) {
            return Direct;
        }
    }

    const std::filesystem::path ExecutableDirectory(platform::VirtualFileSystem::GetExecutableDirectory());
    const std::filesystem::path Cwd = std::filesystem::current_path(Ec);
    const std::array<std::filesystem::path, 5> Candidates = {
#if defined(PLANA_SHADER_SOURCE_DIR)
        std::filesystem::path(PLANA_SHADER_SOURCE_DIR),
#else
        Cwd / "engine" / "render" / "shaders",
#endif
        Cwd / "engine" / "render" / "shaders",
        ExecutableDirectory / "shaders",
        Cwd / "shaders",
        Cwd.parent_path() / "shaders",
    };

    for (const auto& Directory : Candidates) {
        if (!Directory.empty() && std::filesystem::exists(Directory / "PbrCommon.slang", Ec)) {
            return Directory;
        }
    }
    return {};
}

}  // namespace

struct ShaderLoader::ImplState {
    rhi::ShaderCompiler Compiler;
    std::filesystem::path ShaderDirectory;
};

ShaderLoader::ShaderLoader()
    : Impl(std::make_unique<ImplState>()) {}

ShaderLoader::~ShaderLoader() = default;

core::Result<void> ShaderLoader::Initialize(
    const std::string& ConfiguredDirectory,
    const platform::VirtualFileSystem* /*Files*/
) {
    Impl->ShaderDirectory = ResolveShaderDirectory(ConfiguredDirectory);
    if (Impl->ShaderDirectory.empty()) {
        return core::Fail(core::ErrorCode::NotFound, "the Slang shader folder (with PbrCommon.slang) was not found");
    }
    const rhi::ShaderCompilerConfig CompilerConfig{
        .CacheDirectory = platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory()) / "shader_cache",
    };
    return Impl->Compiler.Initialize(CompilerConfig);
}

void ShaderLoader::Shutdown() {
    Impl->Compiler.Shutdown();
}

std::vector<u32> ShaderLoader::Load(const ShaderRecipe& Recipe, std::string& OutDiagnostics) {
    rhi::CompiledShaderBlob Blob = Impl->Compiler.Compile(
        rhi::ShaderCompileRequest{
            .ModuleName = std::string(Recipe.ModuleName),
            .SourcePath = (Impl->ShaderDirectory / Recipe.FileName).string(),
            .EntryPoint = std::string(Recipe.EntryPoint),
            .Stage = Recipe.Stage,
            .SearchPaths = {Impl->ShaderDirectory.string()},
        }
    );
    if (!Blob.Success) {
        OutDiagnostics = std::move(Blob.Diagnostics);
        return {};
    }
    // Shipping builds create the module with Recipe.EntryPoint, so the SPIR-V must use that name.
    if (Blob.Reflection.SpirvEntryPoint != Recipe.EntryPoint) {
        OutDiagnostics =
            std::format("SPIR-V entry point is '{}', not '{}'", Blob.Reflection.SpirvEntryPoint, Recipe.EntryPoint);
        return {};
    }
    return std::move(Blob.SpirvWords);
}

std::vector<u8> ShaderLoader::ReadDataFile(std::string_view FileName) const {
    std::ifstream File(Impl->ShaderDirectory / platform::Utf8ToPath(FileName), std::ios::binary);
    return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
}

const std::filesystem::path& ShaderLoader::GetShaderDirectory() const noexcept {
    return Impl->ShaderDirectory;
}

core::Json ShaderLoader::Inspect() const {
    return core::Json{
        {"source", "slang"},
        {"compiler", Impl->Compiler.Inspect()},
    };
}

core::Result<u32> CookShaders(std::string_view OutDirectory, const std::string& ShaderDirectory) {
    ShaderLoader Loader;
    if (core::Result<void> Started = Loader.Initialize(ShaderDirectory, nullptr); !Started) {
        return core::Fail(std::move(Started).error());
    }
    const std::filesystem::path Output = platform::Utf8ToPath(OutDirectory);
    const PipelineRegistry Recipes;
    u32 Written = 0;
    for (const ShaderRecipe& Recipe : Recipes.GetShaderRecipes()) {
        std::string Diagnostics;
        const std::vector<u32> Spirv = Loader.Load(Recipe, Diagnostics);
        if (Spirv.empty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("{}:{} did not compile: {}", Recipe.FileName, Recipe.EntryPoint, Diagnostics)
            );
        }
        const std::filesystem::path FilePath = Output / CookedShaderFileName(Recipe);
        if (core::Result<void> Stored = platform::WriteFileAtomic(FilePath, core::BytesOfArray(Spirv)); !Stored) {
            return core::Fail(Stored.error());
        }
        ++Written;
    }
    PLANA_LOG_INFO(Render, "Cooked {} shaders into '{}'", Written, OutDirectory);
    return Written;
}

}  // namespace plana::render
