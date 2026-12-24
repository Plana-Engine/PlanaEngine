#include "plana/cooker/GamePackager.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "plana/core/AssetPath.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/platform/PakFile.h"

namespace plana::cooker {

namespace {

namespace fs = std::filesystem;

struct ProjectEntry {
    std::string Name;
    std::string Executable;
};

core::Result<std::string> FindGameExecutable(const fs::path& BinDirectory, std::string_view GameName) {
    const fs::path RegistryPath = BinDirectory / "projects.json";
    const core::Result<std::string> Text = platform::ReadFileText(RegistryPath);
    if (!Text) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("{}: is this the bin folder of a build?", Text.error().Message)
        );
    }
    const core::Result<core::Json> Root = core::Json::Parse(*Text);
    if (!Root) {
        return core::Fail(Root.error().WithContext(PathToUtf8(RegistryPath)));
    }
    core::JsonObjectReader Reader(*Root, "projects.json", core::JsonObjectReader::UnknownKeys::Allow);
    std::vector<ProjectEntry> Projects;
    Reader.ReadArray("projects", Projects, [](core::JsonObjectReader& Item, ProjectEntry& Out) {
        Item.ReadRequired("name", Out.Name);
        Item.ReadRequired("executable", Out.Executable);
    });
    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    for (const ProjectEntry& Project : Projects) {
        if (Project.Name == GameName) {
            return Project.Executable;
        }
    }
    return core::Fail(
        core::ErrorCode::NotFound,
        std::format("{} lists no game '{}'", PathToUtf8(RegistryPath), GameName)
    );
}

core::Result<std::vector<fs::path>> ListPackedFiles(
    const fs::path& Directory,
    const std::vector<std::string>& SkipFolders
) {
    std::vector<fs::path> Files;
    std::error_code Ec;
    for (auto It = fs::recursive_directory_iterator(Directory, Ec); !Ec && It != fs::recursive_directory_iterator();
         It.increment(Ec)) {
        std::error_code EntryEc;
        if (It.depth() == 0 && It->is_directory(EntryEc) &&
            std::ranges::find(SkipFolders, PathToUtf8(It->path().filename())) != SkipFolders.end()) {
            It.disable_recursion_pending();
            continue;
        }
        if (It->is_regular_file(EntryEc)) {
            Files.push_back(It->path());
        }
    }
    if (Ec) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot list the files in {}: {}", PathToUtf8(Directory), Ec.message())
        );
    }
    return Files;
}

bool IsLicenseFile(const fs::path& File) {
    return ToLowerAscii(PathToUtf8(File.filename())).starts_with("license");
}

struct ThirdPartyNotice {
    std::string Title;
    fs::path File;
};

core::Result<std::vector<ThirdPartyNotice>> ListLibraryNotices(const fs::path& Folder) {
    const core::Result<std::vector<fs::path>> Files = ListPackedFiles(Folder, {});
    if (!Files || Files->empty()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "{} holds no library licenses: make packages with scripts/dev/package_game.py",
                PathToUtf8(Folder)
            )
        );
    }
    std::vector<ThirdPartyNotice> Notices;
    for (const fs::path& File : *Files) {
        Notices.push_back({.Title = PathToUtf8(File.stem()), .File = File});
    }
    return Notices;
}

core::Result<std::string> ReadNoticeText(const fs::path& File) {
    constexpr std::string_view Utf8Bom = "\xEF\xBB\xBF";
    core::Result<std::string> Read = platform::ReadFileText(File);
    if (!Read) {
        return core::Fail(std::move(Read).error().WithContext("cannot read the license"));
    }
    std::string Text = *std::move(Read);
    if (Text.starts_with(Utf8Bom)) {
        Text.erase(0, Utf8Bom.size());
    }
    std::erase(Text, '\r');
    Text.erase(Text.find_last_not_of(" \n") + 1);
    if (Text.empty()) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("the license {} is empty", PathToUtf8(File)));
    }
    return Text;
}

core::Result<void> WriteThirdPartyNotices(const fs::path& To, std::vector<ThirdPartyNotice> Notices) {
    std::ranges::sort(Notices, {}, &ThirdPartyNotice::Title);
    // The FreeType license asks for this sentence; every game draws its text with FreeType.
    std::string Text =
        "This software contains the third-party works listed here. Their licenses follow.\n"
        "Portions of this software are based in part on the work of the FreeType Team (https://www.freetype.org).\n\n";
    for (const ThirdPartyNotice& Notice : Notices) {
        Text += std::format("- {}\n", Notice.Title);
    }
    const std::string Rule(80, '=');
    for (const ThirdPartyNotice& Notice : Notices) {
        const core::Result<std::string> License = ReadNoticeText(Notice.File);
        if (!License) {
            return core::Fail(License.error());
        }
        Text += std::format("\n{}\n{}\n{}\n\n{}\n", Rule, Notice.Title, Rule, *License);
    }
    std::ofstream Stream(To, std::ios::binary);
    Stream << Text;
    Stream.close();
    if (!Stream) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("cannot write {}", PathToUtf8(To)));
    }
    return {};
}

core::Result<void> CopyExecutable(const fs::path& From, const fs::path& To) {
    std::error_code Ec;
    if (!fs::copy_file(From, To, Ec) || Ec) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot copy {} to {}", PathToUtf8(From), PathToUtf8(To))
        );
    }
    return {};
}

}  // namespace

core::Result<GamePackageSummary> PackageGame(
    std::string_view BinDirectory,
    std::string_view GameName,
    std::string_view OutputDirectory
) {
    const fs::path Bin = Utf8ToPath(BinDirectory);
    const fs::path Out = Utf8ToPath(OutputDirectory);
    std::error_code Ec;
    if (fs::exists(Out, Ec) && !fs::is_empty(Out, Ec)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("{} already holds files: package into a new or empty folder", PathToUtf8(Out))
        );
    }
    const core::Result<std::string> Executable = FindGameExecutable(Bin, GameName);
    if (!Executable) {
        return core::Fail(Executable.error());
    }
    if (!fs::is_regular_file(Bin / *Executable, Ec)) {
        return core::Fail(core::ErrorCode::NotFound, std::format("{} has no {}", PathToUtf8(Bin), *Executable));
    }
    const fs::path CookedShaders = Bin / "shaders" / "cooked";
    if (fs::is_empty(CookedShaders, Ec) || Ec) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format(
                "{} holds no shaders: make packages with scripts/dev/package_game.py",
                PathToUtf8(CookedShaders)
            )
        );
    }

    const std::vector<platform::PakSource> Sources{
        {.Alias = "shader", .Directory = PathToUtf8(Bin / "shaders")},
        {.Alias = "engine", .Directory = PathToUtf8(Bin / "content"), .SkipFolders = {"local", "cooked", "editor"}},
        {.Alias = "cooked", .Directory = PathToUtf8(Bin / "content" / "cooked")},
        {.Alias = "game",
         .Directory = PathToUtf8(Bin / "games" / Utf8ToPath(GameName) / "content"),
         .SkipFolders = {"local"}},
    };
    core::Result<std::vector<ThirdPartyNotice>> Notices = ListLibraryNotices(Bin / "licenses");
    if (!Notices) {
        return core::Fail(Notices.error());
    }
    u32 PackedFileCount = 0;
    std::vector<std::string> UnpackedReferences;
    for (const platform::PakSource& Source : Sources) {
        const fs::path Root = Utf8ToPath(Source.Directory);
        if (!fs::is_directory(Root, Ec)) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format(
                    "the content folder {} is missing: make packages with scripts/dev/package_game.py",
                    Source.Directory
                )
            );
        }
        const core::Result<std::vector<fs::path>> Files = ListPackedFiles(Root, Source.SkipFolders);
        if (!Files) {
            return core::Fail(Files.error());
        }
        for (const fs::path& File : *Files) {
            ++PackedFileCount;
            const fs::path Relative = File.lexically_relative(Root);
            if (IsLicenseFile(File)) {
                Notices->push_back({.Title = Source.Alias + "://" + PathToUtf8(Relative), .File = File});
            }
            if (File.extension() != ".json") {
                continue;
            }
            const core::Result<std::string> Text = platform::ReadFileText(File);
            if (!Text) {
                return core::Fail(Text.error());
            }
            if (Text->contains("engine://local/") || Text->contains("game://local/") ||
                Text->contains(core::EditorContentPrefix)) {
                UnpackedReferences.push_back(Source.Alias + "://" + PathToUtf8(Relative));
            }
        }
    }
    if (!UnpackedReferences.empty()) {
        std::string List;
        for (const std::string& Reference : UnpackedReferences) {
            List += "\n  " + Reference;
        }
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "these files name local-only content (engine://local/ or game://local/) or Editor content ({}), which "
                "a package may not hold:{}",
                core::EditorContentPrefix,
                List
            )
        );
    }

    const fs::path Data = Out / platform::PackageDataFolderName;
    GamePackageSummary Summary{};
    Summary.PackedFileCount = PackedFileCount;
    Summary.PakPath = PathToUtf8(Data / (std::string(GameName) + ".pak"));
    fs::create_directories(Data, Ec);
    if (core::Result<void> Written = platform::WritePakFile(Summary.PakPath, Sources); !Written) {
        return core::Fail(Written.error());
    }

    if (core::Result<void> Written = WriteThirdPartyNotices(Data / "ThirdPartyNotices.txt", *std::move(Notices));
        !Written) {
        return core::Fail(Written.error());
    }
    if (core::Result<void> Copied = CopyExecutable(Bin / *Executable, Out / *Executable); !Copied) {
        return core::Fail(Copied.error());
    }
    return Summary;
}

}  // namespace plana::cooker
