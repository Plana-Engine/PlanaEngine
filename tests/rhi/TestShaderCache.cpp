#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/rhi/ShaderCompiler.h"

namespace {

using plana::rhi::CompiledShaderBlob;
using plana::rhi::ShaderCompiler;
using plana::rhi::ShaderCompilerConfig;
using plana::rhi::ShaderCompileRequest;
using plana::rhi::ShaderStage;

void WriteText(const std::filesystem::path& Path, std::string_view Text) {
    std::ofstream File(Path, std::ios::binary | std::ios::trunc);
    File << Text;
}

// The compute shader of these tests: its module imports one file and includes another, and every buffer it declares
// has a struct element, so the reflection carries element fields.
constexpr std::string_view MainSource = R"(
import CacheImported;
#include "CacheIncluded.slang"

struct Particle {
    float3 Position;
    uint Flags;
};

[[vk::binding(0, 0)]] RWStructuredBuffer<Particle> Particles;

[shader("compute")]
[numthreads(GroupWidth, 1, 1)]
void Main(uint3 Id : SV_DispatchThreadID) {
    Particles[Id.x].Position *= ImportedScale();
}
)";

constexpr std::string_view ImportedSource = R"(
module CacheImported;
public float ImportedScale() { return 2.0; }
)";

struct ShaderFolder {
    plana::test::ScopedTemporaryDirectory Sources{"plana_shader_cache_sources"};
    plana::test::ScopedTemporaryDirectory Cache{"plana_shader_cache"};

    ShaderFolder() {
        WriteText(Sources.Path / "CacheMain.slang", MainSource);
        WriteText(Sources.Path / "CacheImported.slang", ImportedSource);
        WriteText(Sources.Path / "CacheIncluded.slang", "static const uint GroupWidth = 64;\n");
    }

    [[nodiscard]] ShaderCompileRequest Request() const {
        return {
            .ModuleName = "CacheMain",
            .SourcePath = (Sources.Path / "CacheMain.slang").string(),
            .EntryPoint = "Main",
            .Stage = ShaderStage::Compute,
            .SearchPaths = {Sources.Path.string()},
        };
    }
};

struct CompileRun {
    CompiledShaderBlob Blob;
    plana::u64 Compiled = 0;
    plana::u64 CacheHits = 0;
};

// One compile on a fresh compiler, as a new engine run would do it.
[[nodiscard]] CompileRun CompileOnce(const std::filesystem::path& CacheDirectory, const ShaderCompileRequest& Request) {
    ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize(ShaderCompilerConfig{.CacheDirectory = CacheDirectory}));
    CompileRun Run{.Blob = Compiler.Compile(Request)};
    const plana::core::Json Info = Compiler.Inspect();
    Run.Compiled = Info["compiled_count"].AsU64().value_or(0);
    Run.CacheHits = Info["cache_hit_count"].AsU64().value_or(0);
    return Run;
}

}  // namespace

TEST_CASE("Shader reflection reads back from its JSON unchanged", "[rhi][slang][shader_cache]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const ShaderFolder Folder;
    const CompileRun Run = CompileOnce({}, Folder.Request());
    REQUIRE(Run.Blob.Success);
    REQUIRE_FALSE(Run.Blob.Reflection.Bindings.empty());
    REQUIRE_FALSE(Run.Blob.Reflection.Bindings.front().ElementFields.empty());

    const plana::core::Result<plana::rhi::ShaderReflection> ReadBack =
        plana::rhi::ShaderReflection::FromJson(Run.Blob.Reflection.ToJson());
    REQUIRE(ReadBack);
    CHECK(*ReadBack == Run.Blob.Reflection);
}

TEST_CASE("A cached shader is used until a file it imports or includes changes", "[rhi][slang][shader_cache]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const ShaderFolder Folder;

    const CompileRun First = CompileOnce(Folder.Cache.Path, Folder.Request());
    REQUIRE(First.Blob.Success);
    CHECK(First.Compiled == 1u);
    CHECK(First.CacheHits == 0u);

    const CompileRun Second = CompileOnce(Folder.Cache.Path, Folder.Request());
    REQUIRE(Second.Blob.Success);
    CHECK(Second.CacheHits == 1u);
    CHECK(Second.Compiled == 0u);
    CHECK(Second.Blob.SpirvWords == First.Blob.SpirvWords);
    CHECK(Second.Blob.Reflection == First.Blob.Reflection);

    SECTION("an included file") {
        WriteText(Folder.Sources.Path / "CacheIncluded.slang", "static const uint GroupWidth = 32;\n");
        const CompileRun Changed = CompileOnce(Folder.Cache.Path, Folder.Request());
        REQUIRE(Changed.Blob.Success);
        CHECK(Changed.Compiled == 1u);
        CHECK(Changed.Blob.Reflection.ThreadGroupSize[0] == 32u);
        CHECK(CompileOnce(Folder.Cache.Path, Folder.Request()).CacheHits == 1u);
    }
    SECTION("an imported module") {
        WriteText(Folder.Sources.Path / "CacheImported.slang", std::string(ImportedSource) + "\n// edited\n");
        CHECK(CompileOnce(Folder.Cache.Path, Folder.Request()).Compiled == 1u);
    }
    SECTION("the module itself") {
        WriteText(Folder.Sources.Path / "CacheMain.slang", std::string(MainSource) + "\n// edited\n");
        CHECK(CompileOnce(Folder.Cache.Path, Folder.Request()).Compiled == 1u);
    }
    SECTION("a damaged cache file") {
        for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(Folder.Cache.Path)) {
            WriteText(Entry.path(), "damaged");
        }
        const CompileRun Repaired = CompileOnce(Folder.Cache.Path, Folder.Request());
        REQUIRE(Repaired.Blob.Success);
        CHECK(Repaired.Compiled == 1u);
        CHECK(Repaired.Blob.SpirvWords == First.Blob.SpirvWords);
    }
}

TEST_CASE("A shader compiled from text is cached by its text", "[rhi][slang][shader_cache]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Cache("plana_shader_cache_text");
    ShaderCompileRequest Request{
        .ModuleName = "CacheText",
        .SourceCode = "[shader(\"compute\")] [numthreads(8, 1, 1)] void Main() {}\n",
        .EntryPoint = "Main",
        .Stage = ShaderStage::Compute,
    };
    REQUIRE(CompileOnce(Cache.Path, Request).Compiled == 1u);
    CHECK(CompileOnce(Cache.Path, Request).CacheHits == 1u);

    Request.SourceCode = "[shader(\"compute\")] [numthreads(16, 1, 1)] void Main() {}\n";
    const CompileRun Changed = CompileOnce(Cache.Path, Request);
    CHECK(Changed.Compiled == 1u);
    CHECK(Changed.Blob.Reflection.ThreadGroupSize[0] == 16u);
}
