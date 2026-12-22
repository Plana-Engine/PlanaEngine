#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/games/AllGameModules.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SystemScheduler.h"

namespace {

using namespace plana;

[[nodiscard]] std::string TextOf(const core::Json& Value) {
    const std::string* const Text = Value.AsString();
    REQUIRE(Text != nullptr);
    return *Text;
}

// One line per system, "Stage name <- system (why), ...", sorted: only a changed relation changes the text.
[[nodiscard]] std::vector<std::string> DescribeOrder(gameplay::IGameModule* Module) {
    runtime::Runtime EngineRuntime;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("SystemOrder");
    Config.GameModule = Module;
    REQUIRE(EngineRuntime.Initialize(Config));
    const core::Json Stages = EngineRuntime.GetSystemScheduler().Inspect()["stages"];
    std::vector<std::string> Lines;
    for (const world::SystemStage Stage : world::StagesOf<world::SystemStage>) {
        std::vector<std::string> StageLines;
        const core::Json& Systems = Stages[std::string(core::EnumName(Stage))];
        for (usize Index = 0; Index < Systems.Size(); ++Index) {
            const core::Json& RunsAfter = Systems[Index]["runs_after"];
            std::vector<std::string> Reasons;
            Reasons.reserve(RunsAfter.Size());
            for (usize Reason = 0; Reason < RunsAfter.Size(); ++Reason) {
                Reasons.push_back(
                    std::format("{} ({})", TextOf(RunsAfter[Reason]["system"]), TextOf(RunsAfter[Reason]["because"]))
                );
            }
            std::ranges::sort(Reasons);
            std::string Line = std::format("{} {}", core::EnumName(Stage), TextOf(Systems[Index]["name"]));
            for (const std::string& Reason : Reasons) {
                Line += std::format("\n    <- {}", Reason);
            }
            StageLines.push_back(std::move(Line));
        }
        std::ranges::sort(StageLines);
        std::ranges::move(StageLines, std::back_inserter(Lines));
    }
    EngineRuntime.Shutdown();
    return Lines;
}

[[nodiscard]] std::string ReadText(const std::filesystem::path& Path) {
    std::ifstream Stream(Path, std::ios::binary);
    std::string Text{std::istreambuf_iterator<char>(Stream), {}};
    std::erase(Text, '\r');
    return Text;
}

void CheckOrderFile(std::string_view Name, const std::vector<std::string>& Lines) {
    std::string Text;
    for (const std::string& Line : Lines) {
        Text += Line + "\n";
    }
    const std::filesystem::path Expected =
        std::filesystem::path(PLANA_TEST_SYSTEM_ORDER_DIR) / std::format("{}.txt", Name);
    if (ReadText(Expected) == Text) {
        SUCCEED();
        return;
    }
    const std::filesystem::path Actual = test::MakeUniqueTemporaryPath(std::format("system_order_{}", Name), ".txt");
    std::ofstream(Actual, std::ios::binary) << Text;
    FAIL_CHECK(
        "the order of the systems changed: compare " << Expected.generic_string() << " with " << Actual.generic_string()
                                                     << " and copy it over if every change is wanted"
    );
}

}  // namespace

TEST_CASE("The system order of the engine and of every game is the reviewed one", "[games][scheduler]") {
    const test::ScopedConsoleSilence Silence;
    const std::vector<std::string> EngineLines = DescribeOrder(nullptr);
    CheckOrderFile("engine", EngineLines);
    for (const std::unique_ptr<gameplay::IGameModule>& Module : games::CreateAllGameModules()) {
        std::vector<std::string> GameLines = DescribeOrder(Module.get());
        std::erase_if(GameLines, [&](const std::string& Line) {
            return std::ranges::find(EngineLines, Line) != EngineLines.end();
        });
        CheckOrderFile(Module->GetName(), GameLines);
    }
}
