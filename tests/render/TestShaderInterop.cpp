#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <regex>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace {

std::filesystem::path GetShaderSourceDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return std::filesystem::path{PLANA_TEST_CONTENT_DIR}.parent_path() / "engine" / "render" / "shaders";
#else
    return std::filesystem::current_path() / "engine" / "render" / "shaders";
#endif
}

std::string ReadTextFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path);
    std::stringstream Buffer;
    Buffer << Stream.rdbuf();
    return Buffer.str();
}

}  // namespace

TEST_CASE("Shaders read shared flags and modes by name", "[render][guardrails]") {
    const std::filesystem::path ShaderDirectory = GetShaderSourceDirectory();
    if (!std::filesystem::exists(ShaderDirectory / "PbrCommon.slang")) {
        SKIP("Slang shader sources are not available next to the test content directory");
    }

    std::vector<std::pair<std::string, std::string>> Sources;
    for (const auto& Entry : std::filesystem::directory_iterator(ShaderDirectory)) {
        if (Entry.path().extension() == ".slang") {
            Sources.emplace_back(Entry.path().filename().string(), ReadTextFile(Entry.path()));
        }
    }

    SECTION("shaders test shared flag words by name, never by literal") {
        static const std::regex LiteralMask(
            R"((Instance\.Flags|MaterialFlags|FilterFlags|PassFlags|ToonFlags)\s*(&|>>)\s*\d)"
        );
        for (const auto& [FileName, Source] : Sources) {
            INFO("shader: " << FileName);
            CHECK_FALSE(std::regex_search(Source, LiteralMask));
        }
    }

    SECTION("shaders compare shading models and view modes by name, never by literal") {
        static const std::regex LiteralCompare(R"((ShadingModel|ViewMode)\s*(==|!=|<=|>=|<|>)\s*\d)");
        for (const auto& [FileName, Source] : Sources) {
            INFO("shader: " << FileName);
            CHECK_FALSE(std::regex_search(Source, LiteralCompare));
        }
    }
}
