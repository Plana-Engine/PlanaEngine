#include "plana/cooker/GamePackager.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "UsedEngineAssets.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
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

// Keeps out of Source the files in Content/cooked that UsedPaths ("cooked/<file>") does not name. That folder also
// holds what older builds cooked and the build's stamps.
core::Result<void> SkipUnusedCookedFiles(
    platform::PakSource& Source,
    const fs::path& Content,
    const std::set<std::string>& UsedPaths
) {
    const core::Result<platform::PakFileList> Files =
        platform::ListPakFiles({.Alias = "cooked", .Directory = PathToUtf8(Content / "cooked")});
    if (!Files) {
        return core::Fail(Files.error());
    }
    const fs::path Manifest = ManifestPathIn(Content / "cooked");
    for (const auto& [LogicalPath, File] : *Files) {
        if (File != Manifest && !UsedPaths.contains(PathToUtf8(File.lexically_relative(Content)))) {
            Source.SkipFiles.insert(PathToUtf8(File.lexically_relative(Utf8ToPath(Source.Directory))));
        }
    }
    return {};
}

core::Result<std::set<std::string>> ListCookedPaths(const fs::path& Content) {
    const core::Result<core::Json> Manifest = LoadManifest(ManifestPathIn(Content / "cooked"));
    if (!Manifest) {
        return core::Fail(Manifest.error());
    }
    std::set<std::string> Paths;
    for (const auto& [Key, Asset] : (*Manifest)["assets"].Members()) {
        Paths.insert(CookedPathOf(Asset));
    }
    return Paths;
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

core::Result<GamePackageSummary> PackageGame(const GamePackageRequest& Request) {
    const fs::path Bin = Utf8ToPath(Request.BinDirectory);
    const fs::path Out = Utf8ToPath(Request.OutputDirectory);
    std::error_code Ec;
    if (fs::exists(Out, Ec) && !fs::is_empty(Out, Ec)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("{} already holds files: package into a new or empty folder", PathToUtf8(Out))
        );
    }
    const core::Result<std::string> Executable = FindGameExecutable(Bin, Request.GameName);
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

    const fs::path EngineContent = Bin / "content";
    const fs::path GameContent = Bin / "games" / Utf8ToPath(Request.GameName) / "content";
    for (const fs::path& Folder : {EngineContent / "cooked", GameContent}) {
        if (!fs::is_directory(Folder, Ec)) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format(
                    "the content folder {} is missing: make packages with scripts/dev/package_game.py",
                    PathToUtf8(Folder)
                )
            );
        }
    }
    const core::Result<UsedEngineAssets> EngineAssets = FindUsedEngineAssets(
        {.EngineContent = EngineContent,
         .GameContent = GameContent,
         .GameSource = Utf8ToPath(Request.GameSourceDirectory)}
    );
    if (!EngineAssets) {
        return core::Fail(EngineAssets.error());
    }
    for (const std::string& Start : EngineAssets->NameStarts) {
        PLANA_LOG_INFO(
            "The game's C++ puts names together from '{}': every engine asset with that start is packed",
            Start
        );
    }
    const core::Result<std::set<std::string>> GameAssets = ListCookedPaths(GameContent);
    if (!GameAssets) {
        return core::Fail(GameAssets.error());
    }

    platform::PakSource CookedSource{.Alias = "cooked", .Directory = PathToUtf8(EngineContent / "cooked")};
    platform::PakSource GameSource{.Alias = "game", .Directory = PathToUtf8(GameContent), .SkipFolders = {"local"}};
    if (core::Result<void> Skipped = SkipUnusedCookedFiles(CookedSource, EngineContent, EngineAssets->CookedPaths);
        !Skipped) {
        return core::Fail(std::move(Skipped).error());
    }
    if (fs::is_directory(GameContent / "cooked", Ec)) {
        if (core::Result<void> Skipped = SkipUnusedCookedFiles(GameSource, GameContent, *GameAssets); !Skipped) {
            return core::Fail(std::move(Skipped).error());
        }
    }
    const std::vector<platform::PakSource> Sources{
        {.Alias = "shader", .Directory = PathToUtf8(Bin / "shaders")},
        {.Alias = "engine", .Directory = PathToUtf8(EngineContent), .SkipFolders = {"local", "cooked"}},
        std::move(CookedSource),
        std::move(GameSource),
    };
    u32 PackedFileCount = 0;
    std::vector<std::string> LocalReferences;
    std::vector<std::pair<fs::path, fs::path>> LicenseFiles;
    for (const platform::PakSource& Source : Sources) {
        const core::Result<platform::PakFileList> Files = platform::ListPakFiles(Source);
        if (!Files) {
            return core::Fail(Files.error());
        }
        for (const auto& [LogicalPath, File] : *Files) {
            ++PackedFileCount;
            if (IsLicenseFile(File)) {
                const fs::path Relative = File.lexically_relative(Utf8ToPath(Source.Directory));
                LicenseFiles.emplace_back(File, fs::path("content") / Source.Alias / Relative);
            }
            if (File.extension() != ".json") {
                continue;
            }
            std::ifstream Stream(File, std::ios::binary);
            const std::string Text{std::istreambuf_iterator<char>(Stream), std::istreambuf_iterator<char>()};
            if (Text.contains("engine://local/") || Text.contains("game://local/")) {
                LocalReferences.push_back(LogicalPath);
            }
        }
    }
    if (!LocalReferences.empty()) {
        std::string List;
        for (const std::string& Reference : LocalReferences) {
            List += "\n  " + Reference;
        }
        return core::Fail(
            core::ErrorCode::Refused,
            std::format(
                "these files name local-only content (engine://local/ or game://local/), which a package may not "
                "hold:{}",
                List
            )
        );
    }

    const fs::path Data = Out / platform::PackageDataFolderName;
    GamePackageSummary Summary{};
    Summary.PackedFileCount = PackedFileCount;
    Summary.PakPath = PathToUtf8(Data / (Request.GameName + ".pak"));
    fs::create_directories(Data, Ec);
    if (core::Result<void> Written = platform::WritePakFile(Summary.PakPath, Sources); !Written) {
        return core::Fail(Written.error());
    }

    const fs::path Licenses = fs::path(platform::PackageDataFolderName) / "licenses";
    std::vector<std::pair<fs::path, fs::path>> Copies{{Bin / *Executable, *Executable}};
    // Third-party notices the build staged (CMakeLists.txt: shipping builds copy each library's copyright file).
    if (const fs::path Notices = Bin / "licenses"; fs::is_directory(Notices, Ec)) {
        const core::Result<platform::PakFileList> StagedNotices =
            platform::ListPakFiles({.Alias = "licenses", .Directory = PathToUtf8(Notices)});
        if (!StagedNotices) {
            return core::Fail(StagedNotices.error());
        }
        for (const auto& [LogicalPath, Notice] : *StagedNotices) {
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
