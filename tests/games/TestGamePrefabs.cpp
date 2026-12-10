#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#include "TestPaths.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace {

// Logical paths ("<Prefix>prefabs/<relative path>") of the .prefab.json files under ContentRoot/prefabs.
[[nodiscard]] std::vector<std::string> ListPrefabs(
    const std::filesystem::path& ContentRoot,
    const std::string& Prefix
) {
    std::vector<std::string> Paths;
    const std::filesystem::path Folder = ContentRoot / "prefabs";
    if (!std::filesystem::is_directory(Folder)) {
        return Paths;
    }
    for (const auto& Entry : std::filesystem::recursive_directory_iterator(Folder)) {
        const std::string Relative = std::filesystem::relative(Entry.path(), Folder).generic_string();
        if (Entry.is_regular_file() && Relative.ends_with(plana::world::PrefabFileSuffix)) {
            Paths.push_back(std::format("{}prefabs/{}", Prefix, Relative));
        }
    }
    std::ranges::sort(Paths);
    return Paths;
}

// Every committed prefab a game can spawn (its own and the engine's) reads and passes every check with the game's
// components registered. Returns the game's own prefab paths.
std::vector<std::string> CheckGamePrefabs(plana::gameplay::IGameModule& Module, const std::string& GameName) {
    const std::filesystem::path EngineContent = plana::test::GetContentDirectory();
    const std::filesystem::path GameContent = EngineContent.parent_path() / "games" / GameName / "content";
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.CustomContentRoot = EngineContent.string();
    Config.GameContentRoot = GameContent.string();
    REQUIRE(Vfs.Initialize(Config));

    plana::world::World Components;
    plana::runtime::Runtime::RegisterEngineComponents(Components);
    plana::gameplay::GameComponentRegistrar Registrar(Components);
    Module.OnRegisterComponents(Registrar);

    std::vector<std::string> Paths = ListPrefabs(GameContent, "game://");
    const std::vector<std::string> EnginePaths = ListPrefabs(EngineContent, "engine://");
    std::vector<std::string> All = Paths;
    All.insert(All.end(), EnginePaths.begin(), EnginePaths.end());
    for (const std::string& Path : All) {
        CAPTURE(Path);
        plana::world::PrefabTemplate Template;
        std::string Error;
        CHECK(plana::world::ReadPrefabFile(Components, Vfs, plana::world::PrefabPath(Path), Template, Error));
        CHECK(Error.empty());
    }
    return Paths;
}

}  // namespace

TEST_CASE("Game prefabs: every committed prefab passes the prefab checks", "[games][prefab]") {
    plana::games::first_person_sample::FirstPersonSampleModule FirstPerson;
    const std::vector<std::string> FirstPersonPrefabs = CheckGamePrefabs(FirstPerson, "first_person_sample");
    plana::games::third_person_sample::ThirdPersonSampleModule ThirdPerson;
    (void)CheckGamePrefabs(ThirdPerson, "third_person_sample");

    // The generated name list (plana/games/<game>/Prefabs.h) holds exactly the game's prefab files.
    namespace prefabs = plana::games::first_person_sample::prefabs;
    CHECK(prefabs::ProjectileBall().GetPath() == "game://prefabs/projectile_ball.prefab.json");
    CHECK(std::ranges::find(FirstPersonPrefabs, prefabs::ProjectileBall().GetPath()) != FirstPersonPrefabs.end());
}
