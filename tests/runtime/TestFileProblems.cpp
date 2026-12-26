// What the engine says about files that are broken or gone while it still shows what it read of them.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr std::string_view RoomPath = "game://scenes/room.scene.json";

struct RoomGame {
    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory Folder{"plana_file_problems"};
    std::filesystem::path Room = Folder.Path / "scenes" / "room.scene.json";
    runtime::Runtime Engine;

    RoomGame() {
        std::filesystem::create_directories(Room.parent_path());
        WriteRoom("Chair");
    }
    ~RoomGame() {
        Engine.Shutdown();
    }
    RoomGame(const RoomGame&) = delete;
    RoomGame& operator=(const RoomGame&) = delete;

    void WriteRoom(const std::string& EntityName) const {
        std::ofstream(Room) << R"({"schema_version": 5, "scene_name": "room", "entities": [{"uuid": )"
                            << R"("5f0b3c52-7c1e-4a55-9a0e-1f6a9d6c2b11", "name": ")" << EntityName
                            << R"(", "components": {"Transform": {}}}]})";
    }
    [[nodiscard]] core::Result<void> Start(bool StartEmptyWithoutInitialScene = false) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-file-problems", RoomPath);
        Config.GameContentRootDirectory = Folder.Path.string();
        Config.EnableHotReload = true;
        Config.StartEmptyWithoutInitialScene = StartEmptyWithoutInitialScene;
        return Engine.Initialize(Config);
    }
    [[nodiscard]] std::string FindRoomProblem() const {
        const auto Found = Engine.GetFileProblems().find(std::string(RoomPath));
        return Found != Engine.GetFileProblems().end() ? Found->second : std::string();
    }
};

}  // namespace

TEST_CASE("A scene file broken from outside is not saved over", "[runtime][scene]") {
    RoomGame Game;
    REQUIRE(Game.Start());
    CHECK(Game.Engine.GetFileProblems().empty());

    constexpr std::string_view HalfWritten = R"({"schema_version": 5, "entities": [)";
    std::ofstream(Game.Room) << HalfWritten;
    REQUIRE(Game.Engine.StepFrames(6) == 6);
    CHECK_FALSE(Game.FindRoomProblem().empty());
    CHECK(Game.Engine.GetWorld().FindEntityByName("Chair").IsValid());

    CHECK(test::FailureMessage(Game.Engine.SaveScene(std::string(RoomPath))).contains("save to another path"));
    std::string Kept;
    std::getline(std::ifstream(Game.Room), Kept);
    CHECK(Kept == HalfWritten);
    CHECK(Game.Engine.SaveScene("game://scenes/copy.scene.json"));

    Game.WriteRoom("Table");
    REQUIRE(Game.Engine.StepFrames(6) == 6);
}

TEST_CASE("A scene file that is gone is told until it is back", "[runtime][scene]") {
    RoomGame Game;
    REQUIRE(Game.Start());
    std::filesystem::remove(Game.Room);
    REQUIRE(Game.Engine.StepFrames(6) == 6);
    CHECK(Game.FindRoomProblem().contains("gone"));

    CHECK(Game.Engine.SaveScene("game://scenes/copy.scene.json"));
    Game.WriteRoom("Chair");
    REQUIRE(Game.Engine.StepFrames(6) == 6);
    CHECK(Game.FindRoomProblem().empty());
}

TEST_CASE("The Editor starts empty when its first scene does not load", "[runtime][scene]") {
    RoomGame Game;
    std::ofstream(Game.Room) << "{";
    SECTION("a game stops") {
        CHECK_FALSE(Game.Start());
    }
    SECTION("the Editor shows an empty world and says why") {
        REQUIRE(Game.Start(true));
        CHECK_FALSE(Game.FindRoomProblem().empty());
        CHECK(Game.Engine.StepFrames(2) == 2);
    }
}
