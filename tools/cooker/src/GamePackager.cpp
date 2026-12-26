#include "plana/cooker/GamePackager.h"

#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "UsedEngineAssets.h"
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

struct ThirdPartyNotice {
    std::string Title;
    fs::path File;
};

core::Result<std::vector<ThirdPartyNotice>> ListLibraryNotices(const fs::path& Folder) {
    const core::Result<platform::PakFileList> Files =
        platform::ListPakFiles({.Alias = "licenses", .Directory = PathToUtf8(Folder)});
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
    for (const auto& [LogicalPath, File] : *Files) {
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

core::Result<GamePackageSummary> PackageGame(const GamePackageOptions& Options) {
    const fs::path Bin = Utf8ToPath(Options.BinDirectory);
    const fs::path Out = Utf8ToPath(Options.OutputDirectory);
    std::error_code Ec;
    if (fs::exists(Out, Ec) && !fs::is_empty(Out, Ec)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("{} already holds files: package into a new or empty folder", PathToUtf8(Out))
        );
    }
    const core::Result<std::string> Executable = FindGameExecutable(Bin, Options.GameName);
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
    const fs::path GameContent = Bin / "games" / Utf8ToPath(Options.GameName) / "content";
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
         .GameSource = Utf8ToPath(Options.GameSourceDirectory)}
    );
    if (!EngineAssets) {
        return core::Fail(EngineAssets.error());
    }
    const core::Result<std::set<std::string>> GameAssets = ListCookedPaths(GameContent);
    if (!GameAssets) {
        return core::Fail(GameAssets.error());
    }

    platform::PakSource EngineSource{
        .Alias = "engine",
        .Directory = PathToUtf8(EngineContent),
        .SkipFolders = {"local", "cooked", "editor"},
    };
    for (const std::string& File : EngineAssets->FilesWithoutAssets) {
        EngineSource.SkipFiles.insert(File.substr(std::string_view("engine://").size()));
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
        std::move(EngineSource),
        std::move(CookedSource),
        std::move(GameSource),
    };
    core::Result<std::vector<ThirdPartyNotice>> Notices = ListLibraryNotices(Bin / "licenses");
    if (!Notices) {
        return core::Fail(Notices.error());
    }
    u32 PackedFileCount = 0;
    std::vector<std::string> UnpackedReferences;
    for (const platform::PakSource& Source : Sources) {
        const core::Result<platform::PakFileList> Files = platform::ListPakFiles(Source);
        if (!Files) {
            return core::Fail(Files.error());
        }
        for (const auto& [LogicalPath, File] : *Files) {
            ++PackedFileCount;
            if (IsLicenseFile(File)) {
                Notices->push_back({.Title = LogicalPath, .File = File});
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
                UnpackedReferences.push_back(LogicalPath);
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
    Summary.PakPath = PathToUtf8(Data / (Options.GameName + ".pak"));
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
