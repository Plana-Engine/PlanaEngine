#include "GitCheckout.h"

#include <ranges>
#include <string_view>
#include <system_error>

#include "plana/core/AsciiText.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"

namespace plana::editor {

namespace {

// Empty when the file cannot be read.
[[nodiscard]] std::string ReadTrimmed(const std::filesystem::path& File) {
    const core::Result<std::string> Text = platform::ReadFileText(File);
    if (!Text) {
        return {};
    }
    return std::string(core::TrimAscii(*Text));
}

// A worktree's and a submodule's .git is a file that names the real folder ("gitdir: <path>").
[[nodiscard]] std::filesystem::path FindGitDirectory(const std::filesystem::path& Directory) {
    std::error_code Error;
    for (std::filesystem::path Folder = std::filesystem::absolute(Directory, Error); !Folder.empty();
         Folder = Folder.parent_path()) {
        std::filesystem::path Git = Folder / ".git";
        if (std::filesystem::is_directory(Git, Error)) {
            return Git;
        }
        constexpr std::string_view Prefix = "gitdir:";
        if (const std::string Text = ReadTrimmed(Git); Text.starts_with(Prefix)) {
            return (Folder / platform::Utf8ToPath(core::TrimAscii(std::string_view(Text).substr(Prefix.size()))))
                .lexically_normal();
        }
        if (Folder == Folder.parent_path()) {
            break;
        }
    }
    return {};
}

[[nodiscard]] std::string ReadOriginAddress(const std::filesystem::path& Config) {
    const std::string Text = ReadTrimmed(Config);
    bool InOrigin = false;
    for (const auto Part : std::views::split(Text, '\n')) {
        const std::string_view Line = core::TrimAscii(std::string_view(Part));
        if (Line.starts_with('[')) {
            InOrigin = Line == "[remote \"origin\"]";
        } else if (
            const usize Equals = Line.find('=');
            InOrigin && Equals != std::string_view::npos && core::TrimAscii(Line.substr(0, Equals)) == "url"
        ) {
            return std::string(core::TrimAscii(Line.substr(Equals + 1u)));
        }
    }
    return {};
}

// https://host/owner/name.git and git@host:name.git are both "name".
[[nodiscard]] std::string_view GetRepositoryName(std::string_view Address) {
    while (Address.ends_with('/')) {
        Address.remove_suffix(1);
    }
    Address = Address.substr(Address.find_last_of("/\\:") + 1u);
    constexpr std::string_view Suffix = ".git";
    return Address.ends_with(Suffix) ? Address.substr(0, Address.size() - Suffix.size()) : Address;
}

}  // namespace

std::optional<GitCheckout> ReadGitCheckout(const std::filesystem::path& Directory) {
    const std::filesystem::path Git = FindGitDirectory(Directory);
    const std::string Head = Git.empty() ? std::string() : ReadTrimmed(Git / "HEAD");
    if (Head.empty()) {
        return std::nullopt;
    }
    constexpr std::string_view BranchPrefix = "ref: refs/heads/";
    constexpr usize ShortHashLength = 7;
    // A worktree keeps its own HEAD and shares the rest with the folder that commondir names.
    const std::string Shared = ReadTrimmed(Git / "commondir");
    std::error_code Error;
    const std::filesystem::path Common =
        Shared.empty() ? Git : std::filesystem::canonical(Git / platform::Utf8ToPath(Shared), Error);
    std::string Repository(GetRepositoryName(ReadOriginAddress(Common / "config")));
    return GitCheckout{
        .Repository = Repository.empty() ? platform::PathToUtf8(Common.parent_path().filename()) : Repository,
        .Branch = Head.starts_with(BranchPrefix) ? Head.substr(BranchPrefix.size()) : Head.substr(0, ShortHashLength),
    };
}

}  // namespace plana::editor
