#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <system_error>
#include <vector>

#include "TestPaths.h"
#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/GameLibrary.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path BinFolder() {
    return plana::platform::Utf8ToPath(plana::platform::GetCurrentExecutablePath()).parent_path();
}

[[nodiscard]] plana::usize CountLoadedCopies() {
    const std::string OwnPrefix = std::to_string(plana::platform::GetCurrentProcessIdentifier()) + "_";
    plana::usize Count = 0;
    for (const auto& Entry : std::filesystem::directory_iterator(BinFolder() / "game_libraries")) {
        Count += Entry.path().filename().string().starts_with(OwnPrefix) ? 1u : 0u;
    }
    return Count;
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeConfig(
    plana::gameplay::IGameModule& Module,
    const std::filesystem::path& SaveDirectory,
    const std::string& Scene
) {
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = Scene;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    Config.SaveDirectory = SaveDirectory.string();
    return Config;
}

}  // namespace

TEST_CASE("A reloaded game library takes over the running world", "[runtime][game_library]") {
    using namespace plana;
    const test::ScopedTemporaryDirectory Saves{"plana_game_library"};
    core::Result<runtime::GameLibrary> Library = runtime::GameLibrary::Load(PLANA_TEST_GAME_LIBRARY);
    REQUIRE(Library);
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig(Library->GetModule(), Saves.Path, "game://scenes/horror_sample.scene.json")));
    world::World& World = Engine.GetWorld();
    const auto ReadDoor = [&World] {
        return World.SerializeEntity(World.FindEntityByName("LobbyDoor"), core::FieldFilter::All)["components"]["Door"];
    };
    for (i32 Frame = 0; Frame < 10; ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(Engine.EditEntityComponents(
        World.FindEntityByName("LobbyDoor"),
        {{"Door", {{"open", true}}}},
        core::FieldFilter::All
    ));
    REQUIRE(Engine.StepFrame());

    constexpr u64 FramesPastARewindKeyframe = 150;
    for (i32 Swap = 0; Swap < 3; ++Swap) {
        const core::Json DoorBefore = ReadDoor();
        REQUIRE(DoorBefore["open"] == true);
        const u64 TickBefore = Engine.GetStats().SimTicksExecuted;
        const gameplay::IGameModule* const OldModule = Engine.TryGetGameModule();

        const core::Result<std::vector<std::string>> Dropped = Library->Reload(Engine);
        REQUIRE(Dropped);
        CHECK(Dropped->empty());
        CHECK(Engine.TryGetGameModule() == &Library->GetModule());
        CHECK(Engine.TryGetGameModule() != OldModule);
        CHECK(CountLoadedCopies() == 1u);
        CHECK(ReadDoor() == DoorBefore);
        CHECK(Engine.GetStats().SimTicksExecuted == TickBefore);
        for (u64 Frame = 0; Frame < FramesPastARewindKeyframe; ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        CHECK(Engine.GetStats().SimTicksExecuted == TickBefore + FramesPastARewindKeyframe);
        CHECK(ReadDoor()["open"] == true);
    }
    Engine.Shutdown();
}

TEST_CASE("A game library that cannot take over leaves the old one running", "[runtime][game_library]") {
    using namespace plana;
    const test::ScopedTemporaryDirectory Saves{"plana_game_library_refused"};
    core::Result<runtime::GameLibrary> Library = runtime::GameLibrary::Load(PLANA_TEST_GAME_LIBRARY);
    REQUIRE(Library);
    const gameplay::IGameModule* const Module = &Library->GetModule();
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config = MakeConfig(Library->GetModule(), Saves.Path, "game://room.scene.json");
    const test::ScopedTemporaryDirectory Game{"plana_game_library_scene"};
    Config.GameContentRootDirectory = Game.Path.string();
    std::ofstream(Game.Path / "room.scene.json") << R"({"schema_version": 5, "entities": []})";
    REQUIRE(Engine.Initialize(Config));

    std::ofstream(Game.Path / "room.scene.json") << "{ not json";
    const core::Result<std::vector<std::string>> Dropped = Library->Reload(Engine);
    CHECK(test::FailureMessage(Dropped).contains("room.scene.json"));
    CHECK(Engine.TryGetGameModule() == Module);
    CHECK(&Library->GetModule() == Module);
    CHECK(CountLoadedCopies() == 1u);
    CHECK(Engine.StepFrame());
    Engine.Shutdown();
}

TEST_CASE("A game library takes over a world that no file holds", "[runtime][game_library]") {
    using namespace plana;
    const test::ScopedTemporaryDirectory Saves{"plana_game_library_unsaved"};
    core::Result<runtime::GameLibrary> Library = runtime::GameLibrary::Load(PLANA_TEST_GAME_LIBRARY);
    REQUIRE(Library);
    const gameplay::IGameModule* const Module = &Library->GetModule();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig(Library->GetModule(), Saves.Path, {})));
    REQUIRE(Library->Reload(Engine));
    CHECK(Engine.TryGetGameModule() == &Library->GetModule());
    CHECK(Engine.TryGetGameModule() != Module);
    CHECK(Engine.StepFrame());
    Engine.Shutdown();
}

TEST_CASE("Loading a game library says what is wrong with the file", "[runtime][game_library]") {
    using plana::runtime::GameLibrary;
    using plana::test::FailureMessage;
    CHECK(FailureMessage(GameLibrary::Load("no_such_game.dll")).contains("cannot be copied"));
    const std::string NotALibrary = "plana_game_library_tests_broken.dll";
    {
        const std::string Text = "not a library";
        REQUIRE(
            plana::platform::WriteFileAtomic(
                BinFolder() / NotALibrary,
                std::span(reinterpret_cast<const plana::u8*>(Text.data()), Text.size())
            )
        );
    }
    CHECK(FailureMessage(GameLibrary::Load(NotALibrary)).contains("did not load"));
    std::error_code Ignored;
    std::filesystem::remove(BinFolder() / NotALibrary, Ignored);
    CHECK(CountLoadedCopies() == 0u);
}
