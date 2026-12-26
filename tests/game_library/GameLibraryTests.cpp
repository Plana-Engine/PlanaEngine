#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <optional>
#include <span>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "TestPaths.h"
#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/gameplay/GameModule.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/GameLibrary.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path BinFolder() {
    return plana::platform::Utf8ToPath(plana::platform::GetCurrentExecutablePath()).parent_path();
}

[[nodiscard]] plana::usize CountCopiesOf(std::string_view ProcessIdentifier) {
    const std::string OwnPrefix = std::format("{}_", ProcessIdentifier);
    plana::usize Count = 0;
    for (const auto& Entry : std::filesystem::directory_iterator(BinFolder() / "game_libraries")) {
        Count += Entry.path().filename().string().starts_with(OwnPrefix) ? 1u : 0u;
    }
    return Count;
}

[[nodiscard]] plana::usize CountLoadedCopies() {
    return CountCopiesOf(std::to_string(plana::platform::GetCurrentProcessIdentifier()));
}

constexpr std::string_view LibraryUserTest = "Keeps a game library loaded until its input ends";
constexpr std::string_view LoadedBy = "loaded by ";

[[nodiscard]] std::optional<std::string> WaitForLibraryUser(plana::platform::ChildProcess& User) {
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(60);
    while (User.IsRunning() && std::chrono::steady_clock::now() < Deadline) {
        for (const std::string& Line : User.TakeOutputLines()) {
            if (Line.starts_with(LoadedBy)) {
                return Line.substr(LoadedBy.size());
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return std::nullopt;
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeConfig(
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
    REQUIRE(Engine.Initialize(MakeConfig(Saves.Path, "game://scenes/horror_sample.scene.json"), &Library->GetModule()));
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
    runtime::RuntimeConfig Config = MakeConfig(Saves.Path, "game://room.scene.json");
    const test::ScopedTemporaryDirectory Game{"plana_game_library_scene"};
    Config.GameContentRootDirectory = Game.Path.string();
    std::ofstream(Game.Path / "room.scene.json") << R"({"schema_version": 5, "entities": []})";
    REQUIRE(Engine.Initialize(Config, &Library->GetModule()));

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
    REQUIRE(Engine.Initialize(MakeConfig(Saves.Path, {}), &Library->GetModule()));
    REQUIRE(Library->Reload(Engine));
    CHECK(Engine.TryGetGameModule() == &Library->GetModule());
    CHECK(Engine.TryGetGameModule() != Module);
    CHECK(Engine.StepFrame());
    Engine.Shutdown();
}

// Hidden: the test below starts it as a second process.
TEST_CASE("Keeps a game library loaded until its input ends", "[.]") {
    const plana::core::Result<plana::runtime::GameLibrary> Library =
        plana::runtime::GameLibrary::Load(PLANA_TEST_GAME_LIBRARY);
    REQUIRE(Library);
    std::cout << LoadedBy << plana::platform::GetCurrentProcessIdentifier() << '\n' << std::flush;
    std::string Ignored;
    std::getline(std::cin, Ignored);
}

TEST_CASE("Loading a game library keeps the copy of a running process and removes a dead one's", "[game_library]") {
    using namespace plana;
    platform::ChildProcess User;
    REQUIRE(User.Start(
        {.ExecutablePath = platform::GetCurrentExecutablePath(), .Arguments = {std::string(LibraryUserTest)}},
        platform::PathToUtf8(BinFolder())
    ));
    const std::string UserProcess = test::ValueOf(WaitForLibraryUser(User));
    REQUIRE(CountCopiesOf(UserProcess) == 1u);

    CHECK(runtime::GameLibrary::Load(PLANA_TEST_GAME_LIBRARY));
    CHECK(CountCopiesOf(UserProcess) == 1u);

    User.Terminate();
    CHECK(runtime::GameLibrary::Load(PLANA_TEST_GAME_LIBRARY));
    CHECK(CountCopiesOf(UserProcess) == 0u);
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
