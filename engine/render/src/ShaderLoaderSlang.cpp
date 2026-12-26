#include <array>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "ShaderLoader.h"
#include "ShaderSourceDirectory.h"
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
        std::filesystem::path(GetShaderSourceDirectory()),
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
            "PbrTransparentOutput FragmentMainTransparent(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {\n"
            "    return EvaluatePbrTransparentWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());\n"
            "}\n"
        );
    } else if (EntryPoint == "FragmentMainDepthOnly") {
        Combined.append(
            "[shader(\"fragment\")]\n"
            "void FragmentMainDepthOnly(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {\n"
            "    CutHolesWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());\n"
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
    rhi::CompiledShaderBlob Blob = Impl->Compiler.Compile(
        rhi::ShaderCompileRequest{
            .ModuleName = CookedCustomShaderFileName(CustomShaderPath, EntryPoint),
            .SourceCode = BuildCustomSurfaceWrapperSource(UserSource, EntryPoint),
            .EntryPoint = std::string(EntryPoint),
            .Stage = rhi::ShaderStage::Fragment,
            .SearchPaths = {Impl->ShaderDirectory.string()},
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

std::vector<u8> ShaderLoader::ReadDataFile(std::string_view FileName) const {
    return platform::ReadFileBytes(Impl->ShaderDirectory / platform::Utf8ToPath(FileName)).value_or(std::vector<u8>{});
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

namespace {

[[nodiscard]] core::Result<void> WriteCookedShader(
    const std::filesystem::path& File,
    std::string_view Source,
    const std::vector<u32>& Spirv,
    std::string_view Diagnostics
) {
    if (Spirv.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} did not compile: {}", Source, Diagnostics));
    }
    return platform::WriteFileAtomic(File, core::BytesOfArray(Spirv));
}

// Every custom shader a packaged game can name: a material may name a .slang file in any content folder, but packages
// leave these folders out.
[[nodiscard]] std::vector<std::string> ListPackagedCustomShaders(const platform::VirtualFileSystem& Files) {
    std::vector<std::string> Paths;
    for (const std::string_view Root : {"engine://", "game://"}) {
        for (std::string& Path : Files.ListFiles(Root, ".slang", true)) {
            const std::string_view BelowRoot = std::string_view(Path).substr(Root.size());
            if (!BelowRoot.starts_with("local/") && !BelowRoot.starts_with("editor/")) {
                Paths.push_back(std::move(Path));
            }
        }
    }
    return Paths;
}

}  // namespace

core::Result<u32> CookShaders(std::string_view OutDirectory, const platform::VirtualFileSystem& Files) {
    ShaderLoader Loader;
    if (core::Result<void> Started = Loader.Initialize({}, &Files); !Started) {
        return core::Fail(std::move(Started).error());
    }
    const std::filesystem::path Output = platform::Utf8ToPath(OutDirectory);
    u32 Written = 0;
    const PipelineRegistry Recipes;
    for (const ShaderRecipe& Recipe : Recipes.GetShaderRecipes()) {
        std::string Diagnostics;
        const std::vector<u32> Spirv = Loader.Load(Recipe, Diagnostics);
        if (core::Result<void> Stored = WriteCookedShader(
                Output / CookedShaderFileName(Recipe),
                std::format("{}:{}", Recipe.FileName, Recipe.EntryPoint),
                Spirv,
                Diagnostics
            );
            !Stored) {
            return core::Fail(std::move(Stored).error());
        }
        ++Written;
    }
    for (const std::string& Path : ListPackagedCustomShaders(Files)) {
        for (const std::string_view EntryPoint : CustomSurfaceEntryPoints) {
            std::string Diagnostics;
            const std::vector<u32> Spirv = Loader.LoadCustomSurface(Path, EntryPoint, Diagnostics);
            if (core::Result<void> Stored = WriteCookedShader(
                    Output / platform::Utf8ToPath(CookedCustomShaderFileName(Path, EntryPoint)),
                    std::format("{}:{}", Path, EntryPoint),
                    Spirv,
                    Diagnostics
                );
                !Stored) {
                return core::Fail(std::move(Stored).error());
            }
            ++Written;
        }
    }
    PLANA_LOG_INFO("Cooked {} shaders into '{}'", Written, OutDirectory);
    return Written;
}

}  // namespace plana::render
