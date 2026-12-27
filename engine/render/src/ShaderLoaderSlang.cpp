#include <array>
#include <filesystem>
#include <format>
#include <span>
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

core::Result<std::filesystem::path> ResolveShaderDirectory(const std::string& ConfiguredDirectory) {
    std::error_code Ec;
    if (!ConfiguredDirectory.empty()) {
        std::filesystem::path Configured = platform::Utf8ToPath(ConfiguredDirectory);
        if (!std::filesystem::exists(Configured / "PbrCommon.slang", Ec)) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("the configured shader folder '{}' has no PbrCommon.slang", ConfiguredDirectory)
            );
        }
        return Configured;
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
    return core::Fail(core::ErrorCode::NotFound, "the Slang shader folder (with PbrCommon.slang) was not found");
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
    core::Result<std::filesystem::path> ShaderDirectory = ResolveShaderDirectory(ConfiguredDirectory);
    if (!ShaderDirectory) {
        return core::Fail(std::move(ShaderDirectory).error());
    }
    Impl->ShaderDirectory = *std::move(ShaderDirectory);
    const rhi::ShaderCompilerConfig CompilerConfig{
        .CacheDirectory = platform::Utf8ToPath(platform::VirtualFileSystem::GetExecutableDirectory()) / "shader_cache",
    };
    return Impl->Compiler.Initialize(CompilerConfig);
}

void ShaderLoader::Shutdown() {
    Impl->Compiler.Shutdown();
}

namespace {

// What a custom surface shader is compiled with: every entry point of CustomSurfaceEntryPoints.
constexpr std::string_view CustomSurfaceEntryPointSource = R"(
[shader("fragment")]
PbrFragmentOutput FragmentMain(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<CustomSurface, true, false>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
PbrFragmentOutput FragmentMainWithoutToon(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrFragmentWithSurface<CustomSurface, false, true>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
PbrTransparentOutput FragmentMainTransparent(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    return EvaluatePbrTransparentWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
void FragmentMainDepthOnly(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) {
    CutHolesWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
float4 FragmentMainNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    return EvaluateOpaqueNormalRoughnessWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
[shader("fragment")]
float4 FragmentMainGlassNormalRoughness(PbrVertexOutput Input, bool IsFrontFace : SV_IsFrontFace) : SV_Target0 {
    return EvaluateGlassNormalRoughnessWithSurface<CustomSurface>(Input, IsFrontFace, CustomSurface());
}
)";

[[nodiscard]] core::Result<LoadedShader> TakeSpirv(
    core::Result<rhi::CompiledShaderBlob> Compiled,
    std::string_view EntryPoint
) {
    if (!Compiled) {
        return core::Fail(std::move(Compiled).error());
    }
    if (Compiled->Reflection.SpirvEntryPoint != EntryPoint) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("SPIR-V entry point is '{}', not '{}'", Compiled->Reflection.SpirvEntryPoint, EntryPoint)
        );
    }
    return LoadedShader{.Spirv = std::move(Compiled->SpirvWords)};
}

[[nodiscard]] std::vector<core::Result<LoadedShader>> CompileAll(
    rhi::ShaderCompiler& Compiler,
    std::span<const rhi::ShaderCompileOptions> Shaders
) {
    std::vector<core::Result<rhi::CompiledShaderBlob>> Compiled = Compiler.Compile(Shaders);
    std::vector<core::Result<LoadedShader>> Loaded;
    Loaded.reserve(Compiled.size());
    for (usize Index = 0; Index < Compiled.size(); ++Index) {
        Loaded.push_back(TakeSpirv(std::move(Compiled[Index]), Shaders[Index].EntryPoint));
    }
    return Loaded;
}

}  // namespace

std::vector<core::Result<LoadedShader>> ShaderLoader::Load(std::span<const ShaderRecipe> Recipes) {
    std::vector<rhi::ShaderCompileOptions> Shaders;
    Shaders.reserve(Recipes.size());
    for (const ShaderRecipe& Recipe : Recipes) {
        Shaders.push_back({
            .ModuleName = std::string(Recipe.ModuleName),
            .SourcePath = (Impl->ShaderDirectory / Recipe.FileName).string(),
            .EntryPoint = std::string(Recipe.EntryPoint),
            .Stage = Recipe.Stage,
            .SearchPaths = {Impl->ShaderDirectory.string()},
        });
    }
    return CompileAll(Impl->Compiler, Shaders);
}

LoadedCustomSurfaces ShaderLoader::LoadCustomSurfaces(std::span<const std::string> CustomShaderPaths) {
    LoadedCustomSurfaces Surfaces;
    std::vector<rhi::ShaderCompileOptions> Shaders;
    for (const std::string& Path : CustomShaderPaths) {
        const auto FailAll = [&](const core::Error& Failure) {
            Surfaces[Path].assign(CustomSurfaceEntryPoints.size(), core::Fail(Failure));
        };
        if (Impl->Files == nullptr) {
            FailAll({
                .Code = core::ErrorCode::Refused,
                .Message = std::format("Cannot read custom shader '{}' without a VirtualFileSystem", Path),
            });
            continue;
        }
        const core::Result<std::vector<u8>> Bytes = Impl->Files->ReadBytes(Path);
        if (!Bytes) {
            FailAll(Bytes.error().WithContext("Custom shader was not found or could not be read"));
            continue;
        }
        const std::string Source =
            std::format("import PbrLit;\n{}{}", core::AsText(*Bytes), CustomSurfaceEntryPointSource);
        for (const std::string_view EntryPoint : CustomSurfaceEntryPoints) {
            Shaders.push_back({
                .ModuleName = Path,
                .SourceCode = Source,
                .EntryPoint = std::string(EntryPoint),
                .Stage = rhi::ShaderStage::Fragment,
                .SearchPaths = {Impl->ShaderDirectory.string()},
            });
        }
    }
    std::vector<core::Result<LoadedShader>> Loaded = CompileAll(Impl->Compiler, Shaders);
    for (usize Index = 0; Index < Loaded.size(); ++Index) {
        Surfaces[Shaders[Index].ModuleName].push_back(std::move(Loaded[Index]));
    }
    return Surfaces;
}

core::Result<std::vector<u8>> ShaderLoader::ReadDataFile(std::string_view FileName) const {
    return platform::ReadFileBytes(Impl->ShaderDirectory / platform::Utf8ToPath(FileName));
}

const std::filesystem::path& ShaderLoader::GetShaderDirectory() const noexcept {
    return Impl->ShaderDirectory;
}

core::Json ShaderLoader::Inspect() const {
    return core::Json{
        {"Source", "slang"},
        {"Compiler", Impl->Compiler.Inspect()},
    };
}

namespace {

[[nodiscard]] core::Result<void> WriteCookedShader(
    const std::filesystem::path& File,
    std::string_view Source,
    const core::Result<LoadedShader>& Shader
) {
    if (!Shader) {
        return core::Fail(Shader.error().WithContext(std::format("{} did not compile", Source)));
    }
    return platform::WriteFileAtomic(File, core::BytesOfArray(Shader->Spirv));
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
    const std::vector<core::Result<LoadedShader>> EngineShaders = Loader.Load(Recipes.GetShaderRecipes());
    for (usize Index = 0; Index < EngineShaders.size(); ++Index) {
        const ShaderRecipe& Recipe = Recipes.GetShaderRecipes()[Index];
        if (core::Result<void> Stored = WriteCookedShader(
                Output / CookedShaderFileName(Recipe),
                std::format("{}:{}", Recipe.FileName, Recipe.EntryPoint),
                EngineShaders[Index]
            );
            !Stored) {
            return core::Fail(std::move(Stored).error());
        }
        ++Written;
    }
    for (const auto& [Path, Shaders] : Loader.LoadCustomSurfaces(ListPackagedCustomShaders(Files))) {
        for (usize Index = 0; Index < Shaders.size(); ++Index) {
            const std::string_view EntryPoint = CustomSurfaceEntryPoints[Index];
            if (core::Result<void> Stored = WriteCookedShader(
                    Output / platform::Utf8ToPath(CookedCustomShaderFileName(Path, EntryPoint)),
                    std::format("{}:{}", Path, EntryPoint),
                    Shaders[Index]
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
