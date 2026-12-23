#include <algorithm>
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
    const platform::VirtualFileSystem* Files = nullptr;
};

ShaderLoader::ShaderLoader()
    : Impl(std::make_unique<ImplState>()) {}

ShaderLoader::~ShaderLoader() = default;

core::Result<void> ShaderLoader::Initialize(
    const std::string& ConfiguredDirectory,
    const platform::VirtualFileSystem* Files
) {
    Impl->Files = Files;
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
    if (Blob.Reflection.SpirvEntryPoint != Recipe.EntryPoint) {
        OutDiagnostics =
            std::format("SPIR-V entry point is '{}', not '{}'", Blob.Reflection.SpirvEntryPoint, Recipe.EntryPoint);
        return {};
    }
    return std::move(Blob.SpirvWords);
}

namespace {

[[nodiscard]] std::string BuildCustomSurfaceWrapperSource(std::string_view UserSource, std::string_view EntryPoint) {
    std::string Combined;
    Combined.reserve(UserSource.size() + 384u);
    Combined.append("import PbrLit;\n");
    Combined.append(UserSource);
    Combined.append("\n");
    if (EntryPoint == "FragmentMainTransparent") {
        Combined.append(
            "[shader(\"fragment\")]\n"
            "float4 FragmentMainTransparent(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {\n"
            "    return EvaluatePbrTransparentWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());\n"
            "}\n"
        );
    } else if (EntryPoint == "FragmentMainNormalRoughness") {
        Combined.append(
            "[shader(\"fragment\")]\n"
            "float4 FragmentMainNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace)\n"
            "    : SV_Target0 {\n"
            "    return EvaluateOpaqueNormalRoughnessWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());\n"
            "}\n"
        );
    } else if (EntryPoint == "FragmentMainGlassNormalRoughness") {
        Combined.append(
            "[shader(\"fragment\")]\n"
            "float4 FragmentMainGlassNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace)\n"
            "    : SV_Target0 {\n"
            "    return EvaluateGlassNormalRoughnessWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());\n"
            "}\n"
        );
    } else if (EntryPoint == "FragmentMainWithoutToon") {
        Combined.append(
            "[shader(\"fragment\")]\n"
            "PbrFragmentOutput FragmentMainWithoutToon(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {\n"
            "    return EvaluatePbrFragmentWithSurface<CustomSurface, false, true>(Input, IsFrontFace, "
            "CustomSurface());\n"
            "}\n"
        );
    } else {
        Combined.append(
            "[shader(\"fragment\")]\n"
            "PbrFragmentOutput FragmentMain(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {\n"
            "    return EvaluatePbrFragmentWithSurface<CustomSurface, true, false>(Input, IsFrontFace, "
            "CustomSurface());\n"
            "}\n"
        );
    }
    return Combined;
}

[[nodiscard]] std::vector<u32> CompileCustomSurfaceSource(
    rhi::ShaderCompiler& Compiler,
    const std::filesystem::path& EngineShaderDirectory,
    std::string_view CustomShaderPath,
    std::string_view UserSource,
    std::string_view EntryPoint,
    std::string& OutDiagnostics
) {
    const std::string CombinedSource = BuildCustomSurfaceWrapperSource(UserSource, EntryPoint);
    rhi::CompiledShaderBlob Blob = Compiler.Compile(
        rhi::ShaderCompileRequest{
            .ModuleName = CookedCustomShaderFileName(CustomShaderPath, EntryPoint),
            .SourceCode = CombinedSource,
            .EntryPoint = std::string(EntryPoint),
            .Stage = rhi::ShaderStage::Fragment,
            .SearchPaths = {EngineShaderDirectory.string()},
        }
    );
    if (!Blob.Success) {
        OutDiagnostics = std::move(Blob.Diagnostics);
        return {};
    }
    if (Blob.Reflection.SpirvEntryPoint != EntryPoint) {
        OutDiagnostics =
            std::format("SPIR-V entry point is '{}', not '{}'", Blob.Reflection.SpirvEntryPoint, EntryPoint);
        return {};
    }
    return std::move(Blob.SpirvWords);
}

[[nodiscard]] core::Result<u32> CookCustomShadersInDirectory(
    rhi::ShaderCompiler& Compiler,
    const std::filesystem::path& EngineShaderDirectory,
    const std::filesystem::path& ShadersRoot,
    std::string_view LogicalPrefix,
    const std::filesystem::path& OutputDirectory
) {
    std::error_code Ec;
    if (!std::filesystem::is_directory(ShadersRoot, Ec)) {
        return 0u;
    }
    std::vector<std::filesystem::path> Files;
    for (const auto& Entry : std::filesystem::recursive_directory_iterator(ShadersRoot, Ec)) {
        if (Entry.is_regular_file(Ec) && Entry.path().extension() == ".slang") {
            Files.push_back(Entry.path());
        }
    }
    std::ranges::sort(Files);

    u32 Written = 0;
    constexpr std::array<std::string_view, 5> EntryPoints = {
        "FragmentMain",
        "FragmentMainWithoutToon",
        "FragmentMainTransparent",
        "FragmentMainNormalRoughness",
        "FragmentMainGlassNormalRoughness",
    };
    for (const std::filesystem::path& File : Files) {
        std::ifstream Input(File, std::ios::binary);
        if (!Input.is_open()) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("Cannot open custom shader '{}'", platform::PathToUtf8(File))
            );
        }
        const std::string UserSource((std::istreambuf_iterator<char>(Input)), std::istreambuf_iterator<char>());
        const std::filesystem::path Relative = std::filesystem::relative(File, ShadersRoot, Ec);
        const std::string LogicalPath =
            std::format("{}{}", LogicalPrefix, platform::PathToUtf8(Relative.generic_string()));

        for (const std::string_view EntryPoint : EntryPoints) {
            std::string Diagnostics;
            const std::vector<u32> Spirv = CompileCustomSurfaceSource(
                Compiler,
                EngineShaderDirectory,
                LogicalPath,
                UserSource,
                EntryPoint,
                Diagnostics
            );
            if (Spirv.empty()) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("{}:{} did not compile: {}", LogicalPath, EntryPoint, Diagnostics)
                );
            }
            const std::filesystem::path Destination =
                OutputDirectory / platform::Utf8ToPath(CookedCustomShaderFileName(LogicalPath, EntryPoint));
            if (core::Result<void> Saved = platform::WriteFileAtomic(Destination, core::BytesOfArray(Spirv)); !Saved) {
                return core::Fail(std::move(Saved).error());
            }
            ++Written;
        }
    }
    return Written;
}

[[nodiscard]] core::Result<u32> CookAllCustomShaders(
    rhi::ShaderCompiler& Compiler,
    const std::filesystem::path& EngineShaderDirectory,
    const std::filesystem::path& OutputDirectory
) {
    u32 Written = 0;
    const std::filesystem::path RepoRoot = EngineShaderDirectory.parent_path().parent_path().parent_path();
    std::error_code Ec;
    if (std::filesystem::is_directory(RepoRoot / "content" / "shaders", Ec)) {
        const core::Result<u32> Count = CookCustomShadersInDirectory(
            Compiler,
            EngineShaderDirectory,
            RepoRoot / "content" / "shaders",
            "engine://shaders/",
            OutputDirectory
        );
        if (!Count) {
            return Count;
        }
        Written += *Count;
    }
    if (std::filesystem::is_directory(RepoRoot / "games", Ec)) {
        std::vector<std::filesystem::path> GameDirectories;
        for (const auto& Entry : std::filesystem::directory_iterator(RepoRoot / "games", Ec)) {
            if (Entry.is_directory(Ec)) {
                GameDirectories.push_back(Entry.path());
            }
        }
        std::ranges::sort(GameDirectories);
        for (const std::filesystem::path& GameDirectory : GameDirectories) {
            const std::filesystem::path GameShaders = GameDirectory / "content" / "shaders";
            const core::Result<u32> Count = CookCustomShadersInDirectory(
                Compiler,
                EngineShaderDirectory,
                GameShaders,
                "game://shaders/",
                OutputDirectory
            );
            if (!Count) {
                return Count;
            }
            Written += *Count;
        }
    }
    return Written;
}

}  // namespace

std::vector<u32> ShaderLoader::LoadCustomSurface(
    std::string_view CustomShaderPath,
    std::string_view EntryPoint,
    std::string& OutDiagnostics
) {
    if (Impl->Files == nullptr) {
        OutDiagnostics = std::format("Cannot read custom shader '{}' without a VirtualFileSystem", CustomShaderPath);
        return {};
    }
    const core::Result<std::vector<u8>> Bytes = Impl->Files->ReadBytes(CustomShaderPath);
    if (!Bytes || Bytes->empty()) {
        OutDiagnostics = std::format("Custom shader '{}' was not found or is empty", CustomShaderPath);
        return {};
    }
    const std::string_view UserSource(reinterpret_cast<const char*>(Bytes->data()), Bytes->size());
    return CompileCustomSurfaceSource(
        Impl->Compiler,
        Impl->ShaderDirectory,
        CustomShaderPath,
        UserSource,
        EntryPoint,
        OutDiagnostics
    );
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
    rhi::ShaderCompiler CustomCompiler;
    if (core::Result<void> Started = CustomCompiler.Initialize(
            rhi::ShaderCompilerConfig{
                .CacheDirectory =
                    platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory()) / "shader_cache",
            }
        );
        !Started) {
        return core::Fail(std::move(Started).error());
    }
    core::Result<u32> CustomWritten = CookAllCustomShaders(CustomCompiler, Loader.GetShaderDirectory(), Output);
    CustomCompiler.Shutdown();
    if (!CustomWritten) {
        return CustomWritten;
    }
    Written += *CustomWritten;
    PLANA_LOG_INFO("Cooked {} shaders into '{}'", Written, OutDirectory);
    return Written;
}

}  // namespace plana::render
