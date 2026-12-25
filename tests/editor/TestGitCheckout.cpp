#include <catch2/catch_test_macros.hpp>

#if defined(PLANA_BUILD_EDITOR)
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "GitCheckout.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/platform/FileUtility.h"

using namespace plana;

namespace {

void Write(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream(Path, std::ios::binary) << Text;
}

}  // namespace

TEST_CASE("A Git checkout tells its repository and branch from its files", "[editor][git]") {
    const test::ScopedTemporaryDirectory Root("plana_git_checkout");
    const std::filesystem::path Folder = Root.Path / "work";
    const std::filesystem::path Scenes = Folder / "content" / "scenes";
    std::filesystem::create_directories(Scenes);
    CHECK_FALSE(editor::ReadGitCheckout(Scenes).has_value());

    Write(Folder / ".git" / "HEAD", "ref: refs/heads/feature/doors\n");
    const editor::GitCheckout Local = test::ValueOf(editor::ReadGitCheckout(Scenes));
    CHECK(Local.Repository == "work");
    CHECK(Local.Branch == "feature/doors");

    for (const std::string_view Address :
         {"https://example.com/owner/PlanaEngine.git",
          "https://example.com/owner/PlanaEngine/",
          "git@example.com:PlanaEngine.git",
          R"(C:\repositories\PlanaEngine)"}) {
        INFO(Address);
        Write(
            Folder / ".git" / "config",
            "[remote \"fork\"]\n\turl = https://example.com/other/fork.git\n[remote \"origin\"]\r\n\turl = " +
                std::string(Address) + "\r\n[branch \"main\"]\n\tremote = origin\n"
        );
        CHECK(test::ValueOf(editor::ReadGitCheckout(Scenes)).Repository == "PlanaEngine");
    }

    Write(Folder / ".git" / "HEAD", "0123456789abcdef0123456789abcdef01234567\n");
    CHECK(test::ValueOf(editor::ReadGitCheckout(Scenes)).Branch == "0123456");
}

TEST_CASE("A Git worktree has its own branch and the repository's name", "[editor][git]") {
    const test::ScopedTemporaryDirectory Root("plana_git_worktree");
    const std::filesystem::path Git = Root.Path / "PlanaEngine" / ".git";
    const std::filesystem::path Entry = Git / "worktrees" / "doors";
    const std::filesystem::path Worktree = Root.Path / "doors";
    Write(Git / "HEAD", "ref: refs/heads/main\n");
    Write(Entry / "HEAD", "ref: refs/heads/doors\n");
    Write(Entry / "commondir", "../..\n");
    std::filesystem::create_directories(Worktree);

    for (const std::string& Address :
         {platform::PathToUtf8(Entry), std::string("../PlanaEngine/.git/worktrees/doors")}) {
        INFO(Address);
        Write(Worktree / ".git", "gitdir: " + Address + "\n");
        const editor::GitCheckout Checkout = test::ValueOf(editor::ReadGitCheckout(Worktree));
        CHECK(Checkout.Repository == "PlanaEngine");
        CHECK(Checkout.Branch == "doors");
    }
}
#endif
