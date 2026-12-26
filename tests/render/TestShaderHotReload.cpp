#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetEngineShaderDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return std::filesystem::path{PLANA_TEST_CONTENT_DIR}.parent_path() / "engine" / "render" / "shaders";
#else
    return std::filesystem::current_path() / "engine" / "render" / "shaders";
#endif
}

[[nodiscard]] std::string ReadText(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    std::ostringstream Buffer;
    Buffer << Stream.rdbuf();
    return Buffer.str();
}

void WriteText(const std::filesystem::path& Path, const std::string& Text) {
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    Stream << Text;
}

[[nodiscard]] const u8* CenterPixel(const render::ImageRgba8& Image) {
    const std::size_t Index = ((static_cast<std::size_t>(Image.Height / 2u) * Image.Width) + (Image.Width / 2u)) * 4u;
    return &Image.Pixels[Index];
}

}  // namespace

TEST_CASE("Shader Hot Reload swaps pipelines on edit and keeps them on a compile error", "[render][runtime]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path SourceDirectory = GetEngineShaderDirectory();
    REQUIRE(std::filesystem::exists(SourceDirectory / "ToneMap.slang"));
    const std::filesystem::path ShaderDirectory = plana::test::MakeUniqueTemporaryPath("plana_test_shader_hot_reload");
    std::filesystem::remove_all(ShaderDirectory);
    std::filesystem::copy(SourceDirectory, ShaderDirectory, std::filesystem::copy_options::recursive);
    const std::filesystem::path ToneMapSource = ShaderDirectory / "ToneMap.slang";
    const std::string Original = ReadText(ToneMapSource);
    const std::string OriginalReturn = "return float4(Srgb, 1.0);";
    REQUIRE(Original.find(OriginalReturn) != std::string::npos);

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-shader-hot-reload";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Required;
    Config.Window.Width = 160;
    Config.Window.Height = 120;
    Config.DeterministicClock = true;
    Config.EnableShaderHotReload = true;
    Config.ShaderSearchDirectory = ShaderDirectory.string();

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config) || !Engine.IsGraphicsActive()) {
        std::filesystem::remove_all(ShaderDirectory);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 device for the shader Hot Reload test");
    }
    REQUIRE(Engine.PatchTuning("render", core::Json{{"anti_aliasing", "Fxaa"}}));
    render::Renderer* Renderer = Engine.TryGetRenderer();
    REQUIRE(Renderer != nullptr);
    REQUIRE(std::filesystem::equivalent(Renderer->GetShaderDirectory(), ShaderDirectory));
    REQUIRE(plana::test::ValueOf(Engine.Inspect()["stats"]["shader_files_watched"].AsU64()) > 0u);

    REQUIRE(Engine.StepFrame());
    render::ImageRgba8 Before{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Before));
    REQUIRE(Before.IsValid());
    CHECK(Engine.GetStats().ShaderHotReloadsApplied == 0u);

    std::string Magenta = Original;
    Magenta.replace(Magenta.find(OriginalReturn), OriginalReturn.size(), "return float4(1.0, 0.0, 1.0, 1.0);");
    WriteText(ToneMapSource, Magenta);
    REQUIRE(Engine.StepFrame());
    REQUIRE(Engine.GetStats().ShaderHotReloadsApplied == 1u);
    render::ImageRgba8 After{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(After));
    REQUIRE(After.IsValid());
    CHECK(After.Pixels != Before.Pixels);
    const u8* Center = CenterPixel(After);
    CHECK(Center[0] > 200u);
    CHECK(Center[1] < 40u);
    CHECK(Center[2] > 200u);
    core::Json Status = Renderer->Inspect()["shader_hot_reload"];
    CHECK(Status["last_result"] == "ok");
    CHECK(Status["applied"] == 1u);
    // Only what draws with the changed shader is made again.
    CHECK(Status["last_pipelines_made"] == 1u);

    WriteText(ToneMapSource, Magenta + "\nthis is not valid slang;\n");
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetStats().ShaderHotReloadsApplied == 1u);
    Status = Renderer->Inspect()["shader_hot_reload"];
    CHECK(Status["last_result"] == "failed");
    CHECK(Status["applied"] == 1u);
    CHECK_FALSE(Status["last_diagnostics"].AsString()->empty());
    render::ImageRgba8 AfterError{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(AfterError));
    CHECK(AfterError.Pixels == After.Pixels);

    WriteText(ToneMapSource, Original);
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetStats().ShaderHotReloadsApplied == 2u);
    CHECK(Renderer->Inspect()["shader_hot_reload"]["last_result"] == "ok");
    render::ImageRgba8 Restored{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Restored));
    CHECK(Restored.Pixels == Before.Pixels);

    const rhi::ValidationStats ValidationStats = Renderer->GetDevice().GetValidationStats();
    INFO("Validation Errors=" << ValidationStats.ErrorCount << " Warnings=" << ValidationStats.WarningCount);
    CHECK(ValidationStats.ErrorCount == 0u);
    CHECK(ValidationStats.WarningCount == 0u);

    Engine.Shutdown();
    std::filesystem::remove_all(ShaderDirectory);
}

TEST_CASE("A configured shader folder without the shaders is an error that names it", "[render][runtime]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    if (!plana::test::IsGpuRequired()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 device for the shader folder test");
    }
    render::RendererConfig Config{};
    Config.ShaderSearchDirectory = "no/such/shader_folder";
    render::Renderer Renderer;
    const core::Result<void> Started = Renderer.Initialize(Config);
    REQUIRE_FALSE(Started);
    CHECK(Started.error().Message.contains("no/such/shader_folder"));
}
