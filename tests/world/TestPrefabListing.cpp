#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Prefab.h"

// The Content Browser's prefab list: every prefab file of the content roots, subfolders included.

TEST_CASE("Prefab: ListPrefabPaths lists the prefab files of the content roots", "[world][prefab]") {
    const plana::test::ScopedTemporaryDirectory Content("prefab_list");
    std::filesystem::create_directories(Content.Path / "prefabs" / "props");
    std::filesystem::create_directories(Content.Path / "scenes");
    std::ofstream(Content.Path / "prefabs" / "tree.prefab.json") << "{}";
    std::ofstream(Content.Path / "prefabs" / "props" / "lamp.prefab.json") << "{}";
    std::ofstream(Content.Path / "prefabs" / "notes.json") << "{}";
    std::ofstream(Content.Path / "scenes" / "level.prefab.json") << "{}";

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.GameContentRoot = Content.Path.string();
    REQUIRE(Vfs.Initialize(Config));

    // The engine's own prefabs (the repository's content/prefabs/) come first, sorted; then exactly the game's.
    std::vector<std::string> Engine;
    std::vector<std::string> Game;
    for (const plana::world::PrefabPath& Prefab : plana::world::ListPrefabPaths(Vfs)) {
        const bool IsEngine = Prefab.GetPath().starts_with("engine://prefabs/");
        CHECK((IsEngine ? Game.empty() : Prefab.GetPath().starts_with("game://")));
        (IsEngine ? Engine : Game).push_back(Prefab.GetPath());
    }
    CHECK(std::ranges::is_sorted(Engine));
    CHECK(Game == std::vector<std::string>{"game://prefabs/props/lamp.prefab.json", "game://prefabs/tree.prefab.json"});
}
