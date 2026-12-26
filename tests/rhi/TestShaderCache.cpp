#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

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

[[nodiscard]] CompileRun CompileOnce(const std::filesystem::path& CacheDirectory, const ShaderCompileRequest& Request) {
    ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize(ShaderCompilerConfig{.CacheDirectory = CacheDirectory}));
    CompileRun Run{.Blob = Compiler.Compile(Request)};
    const plana::core::Json Info = Compiler.Inspect();
    REQUIRE(Info["compiled_count"].IsNumber());
    REQUIRE(Info["cache_hit_count"].IsNumber());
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

TEST_CASE(
    "The cache never keeps a shader under the text its import got while it compiled",
    "[rhi][slang][shader_cache]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const ShaderFolder Folder;
    const std::filesystem::path Imported = Folder.Sources.Path / "CacheImported.slang";
    const auto SaveImport = [&](std::string_view Scale) {
        // Replaced in one step, as an editor saves it.
        const std::filesystem::path Saved = Folder.Sources.Path / "CacheImported.saved";
        WriteText(
            Saved,
            std::string("module CacheImported;\npublic float ImportedScale() { return ") + std::string(Scale) + "; }\n"
        );
        std::error_code Ec;
        std::filesystem::rename(Saved, Imported, Ec);
    };

    std::vector<ShaderCompileRequest> Requests(16, Folder.Request());
    for (plana::usize Index = 0; Index < Requests.size(); ++Index) {
        Requests[Index].ModuleName += std::to_string(Index);
    }
    {
        std::atomic<bool> Compiling = true;
        std::thread Editor([&] {
            while (Compiling) {
                SaveImport("3.0");
                SaveImport("2.0");
            }
        });
        // Windows can refuse to open a file that is being replaced. Such a compile fails and must keep nothing.
        plana::usize Succeeded = 0;
        for (const ShaderCompileRequest& Request : Requests) {
            if (CompileOnce(Folder.Cache.Path, Request).Blob.Success) {
                ++Succeeded;
            }
        }
        Compiling = false;
        Editor.join();
        CHECK(Succeeded > 0u);
    }
    SaveImport("2.0");

    for (const ShaderCompileRequest& Request : Requests) {
        CHECK(CompileOnce(Folder.Cache.Path, Request).Blob.SpirvWords == CompileOnce({}, Request).Blob.SpirvWords);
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

TEST_CASE("Shaders compiled together come out as when compiled alone", "[rhi][slang]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const auto MakeRequest = [](std::string Module, plana::u32 Width, std::string EntryPoint) {
        return ShaderCompileRequest{
            .ModuleName = std::move(Module),
            .SourceCode = "[shader(\"compute\")] [numthreads(" + std::to_string(Width) + ", 1, 1)] void First() {}\n" +
                "[shader(\"compute\")] [numthreads(" + std::to_string(Width + 1u) + ", 1, 1)] void Second() {}\n",
            .EntryPoint = std::move(EntryPoint),
            .Stage = ShaderStage::Compute,
        };
    };
    // Two texts under one module name, entry points out of order and one that does not exist.
    const std::vector<ShaderCompileRequest> Requests{
        MakeRequest("Same", 8u, "Second"),
        MakeRequest("Same", 16u, "First"),
        MakeRequest("Other", 32u, "First"),
        MakeRequest("Same", 8u, "Missing"),
        MakeRequest("Same", 8u, "First"),
        MakeRequest("Same", 16u, "Second"),
    };

    ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize({}));
    const std::vector<CompiledShaderBlob> Together = Compiler.Compile(Requests);
    REQUIRE(Together.size() == Requests.size());
    for (plana::usize Index = 0; Index < Requests.size(); ++Index) {
        CAPTURE(Index);
        const CompiledShaderBlob Alone = Compiler.Compile(Requests[Index]);
        CHECK(Together[Index].Success == (Requests[Index].EntryPoint != "Missing"));
        CHECK(Together[Index].Success == Alone.Success);
        CHECK(Together[Index].SpirvWords == Alone.SpirvWords);
        CHECK(Together[Index].Reflection == Alone.Reflection);
    }
    CHECK(Compiler.Compile(std::vector<ShaderCompileRequest>{}).empty());
}
