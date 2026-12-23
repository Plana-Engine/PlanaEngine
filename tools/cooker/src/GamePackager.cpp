#include "plana/cooker/GamePackager.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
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
    std::ifstream File(RegistryPath, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("{} is missing or not JSON: is this the bin folder of a build?", PathToUtf8(RegistryPath))
        );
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

core::Result<void> CopyInto(const fs::path& From, const fs::path& To) {
    std::error_code Ec;
    fs::create_directories(To.parent_path(), Ec);
    if (Ec || !fs::copy_file(From, To, fs::copy_options::overwrite_existing, Ec) || Ec) {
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
    u32 PackedFileCount = 0;
    std::vector<std::string> UnpackedReferences;
    std::vector<std::pair<fs::path, fs::path>> LicenseFiles;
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
                LicenseFiles.emplace_back(File, fs::path("content") / Source.Alias / Relative);
            }
            if (File.extension() != ".json") {
                continue;
            }
            std::ifstream Stream(File, std::ios::binary);
            const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
            if (Text.contains("engine://local/") || Text.contains("game://local/") ||
                Text.contains(core::EditorContentPrefix)) {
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

    const fs::path Licenses = fs::path(platform::PackageDataFolderName) / "licenses";
    std::vector<std::pair<fs::path, fs::path>> Copies{{Bin / *Executable, *Executable}};
    // Third-party notices the build staged (CMakeLists.txt: shipping builds copy each library's copyright file).
    if (const fs::path Notices = Bin / "licenses"; fs::is_directory(Notices, Ec)) {
        const core::Result<std::vector<fs::path>> StagedNotices = ListPackedFiles(Notices, {});
        if (!StagedNotices) {
            return core::Fail(StagedNotices.error());
        }
        for (const fs::path& Notice : *StagedNotices) {
            Copies.emplace_back(Notice, Licenses / Notice.lexically_relative(Notices));
        }
    }
    for (const auto& [From, To] : LicenseFiles) {
        Copies.emplace_back(From, Licenses / To);
    }
    for (const auto& [From, To] : Copies) {
        if (core::Result<void> Copied = CopyInto(From, Out / To); !Copied) {
            return core::Fail(Copied.error());
        }
    }
    Summary.CopiedFileCount = static_cast<u32>(Copies.size());
    return Summary;
}

}  // namespace plana::cooker
