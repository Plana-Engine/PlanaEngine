#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <string>
#include <vector>

#include "TestPaths.h"
#include "plana/core/PathText.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/first_person_sample/Prefabs.h"
#include "plana/games/template_3d/Template3dModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace {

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
        if (Entry.is_regular_file() && Relative.ends_with(plana::core::PrefabFileSuffix)) {
            Paths.push_back(std::format("{}prefabs/{}", Prefix, Relative));
        }
    }
    std::ranges::sort(Paths);
    return Paths;
}

std::vector<std::string> CheckGamePrefabs(plana::gameplay::IGameModule& Module, const std::string& GameName) {
    const std::filesystem::path EngineContent = plana::test::GetContentDirectory();
    const std::filesystem::path GameContent = EngineContent.parent_path() / "games" / GameName / "content";
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.CustomContentRoot = EngineContent.string();
    Config.GameContentRoot = GameContent.string();
    Vfs.Initialize(Config);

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
        const auto Read =
            plana::world::ReadPrefabFile(Components, Vfs, plana::core::PrefabPath(plana::core::PathText{Path}));
        CHECK(Read);
        if (!Read) {
            CAPTURE(Read.error().Message);
        }
    }
    return Paths;
}

}  // namespace

TEST_CASE("Game prefabs: every committed prefab passes the prefab checks", "[games][prefab]") {
    plana::games::first_person_sample::FirstPersonSampleModule FirstPerson;
    const std::vector<std::string> FirstPersonPrefabs = CheckGamePrefabs(FirstPerson, "first_person_sample");
    plana::games::third_person_sample::ThirdPersonSampleModule ThirdPerson;
    CheckGamePrefabs(ThirdPerson, "third_person_sample");
    plana::games::template_3d::Template3dModule Template3d;
    CheckGamePrefabs(Template3d, "template_3d");

    namespace prefabs = plana::games::first_person_sample::prefabs;
    CHECK(prefabs::ProjectileBall().GetPath() == "game://prefabs/projectile_ball.prefab.json");
    CHECK(std::ranges::find(FirstPersonPrefabs, prefabs::ProjectileBall().GetPath()) != FirstPersonPrefabs.end());
}
