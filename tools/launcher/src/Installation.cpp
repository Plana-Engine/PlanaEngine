#include "plana/launcher/Installation.h"

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <set>
#include <span>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <utility>

#include "plana/platform/Archive.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Sha256.h"

namespace plana::launcher {

namespace {

namespace fs = std::filesystem;

using HashByPath = std::unordered_map<std::string_view, std::string_view>;

HashByPath MapHashes(const ReleaseManifest& Manifest) {
    HashByPath Hashes;
    for (const ReleasePack& Pack : Manifest.Packs) {
        for (const ReleaseFile& File : Pack.Files) {
            Hashes.emplace(File.Path, File.Sha256);
        }
    }
    return Hashes;
}

std::set<std::string_view> ListPaths(const ReleaseManifest& Manifest) {
    std::set<std::string_view> Paths;
    for (const ReleasePack& Pack : Manifest.Packs) {
        for (const ReleaseFile& File : Pack.Files) {
            Paths.insert(File.Path);
        }
    }
    return Paths;
}

bool IsPackNeeded(const ReleaseManifest& Release, const std::string& Pack, const ProductNames& Products) {
    bool IsForAll = true;
    for (const ReleaseProduct& Product : Release.Products) {
        if (std::ranges::contains(Product.Packs, Pack)) {
            if (Products.contains(Product.Name)) {
                return true;
            }
            IsForAll = false;
        }
    }
    return IsForAll;
}

core::Result<void> MoveFile(const fs::path& From, const fs::path& To) {
    std::error_code Error;
    fs::create_directories(To.parent_path(), Error);
    if (!Error) {
        fs::rename(From, To, Error);
    }
    if (Error) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot write {}: {}", platform::PathToUtf8(To), Error.message())
        );
    }
    return {};
}

core::Result<void> RemoveFile(const fs::path& Path) {
    std::error_code Error;
    fs::remove(Path, Error);
    if (Error) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("cannot delete {}: {}", platform::PathToUtf8(Path), Error.message())
        );
    }
    return {};
}

void RemoveEmptyFolders(fs::path Folder, const fs::path& Top) {
    std::error_code Error;
    while (Folder != Top && fs::is_empty(Folder, Error) && !Error) {
        fs::remove(Folder, Error);
        Folder = Folder.parent_path();
    }
}

// Moves a file the user changed away from the engine folder. Known: the hashes this file has when nobody touched it.
core::Result<bool> KeepIfChanged(
    const fs::path& File,
    const fs::path& KeptFile,
    std::span<const std::string_view> Known
) {
    std::error_code Error;
    if (!fs::is_regular_file(File, Error)) {
        return false;
    }
    core::Result<std::string> Hash = platform::Sha256HexOfFile(File);
    if (!Hash) {
        return core::Fail(std::move(Hash).error());
    }
    if (std::ranges::contains(Known, *Hash)) {
        return false;
    }
    if (core::Result<void> Moved = MoveFile(File, KeptFile); !Moved) {
        return core::Fail(std::move(Moved).error());
    }
    return true;
}

// Deletes the files of Old that no pack in StillUsed names.
core::Result<u32> RemoveOldFiles(
    const ReleasePack& Old,
    const std::set<std::string_view>& StillUsed,
    const fs::path& EngineFolder,
    const fs::path& KeptFolder
) {
    u32 KeptCount = 0;
    for (const ReleaseFile& File : Old.Files) {
        if (StillUsed.contains(File.Path)) {
            continue;
        }
        const fs::path Target = EngineFolder / platform::Utf8ToPath(File.Path);
        const std::array<std::string_view, 1> Known{File.Sha256};
        core::Result<bool> Kept = KeepIfChanged(Target, KeptFolder / platform::Utf8ToPath(File.Path), Known);
        if (!Kept) {
            return core::Fail(std::move(Kept).error());
        }
        KeptCount += *Kept ? 1U : 0U;
        if (core::Result<void> Removed = RemoveFile(Target); !Removed) {
            return core::Fail(std::move(Removed).error());
        }
        RemoveEmptyFolders(Target.parent_path(), EngineFolder);
    }
    return KeptCount;
}

}  // namespace

Installation::Installation(fs::path InRoot)
    : Root(std::move(InRoot)) {}

fs::path Installation::GetEngineFolder() const {
    return Root / "engine";
}

fs::path Installation::GetDownloadFolder() const {
    return Root / "downloads";
}

fs::path Installation::GetKeptChangesFolder() const {
    return Root / "kept_changes";
}

core::Result<std::optional<ReleaseManifest>> Installation::ReadInstalled() const {
    const fs::path Path = Root / "installed.json";
    std::error_code Error;
    if (!fs::exists(Path, Error)) {
        return std::optional<ReleaseManifest>{};
    }
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Path);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    core::Result<ReleaseManifest> Installed =
        ParseReleaseManifest(std::string_view(reinterpret_cast<const char*>(Bytes->data()), Bytes->size()));
    if (!Installed) {
        return core::Fail(std::move(Installed).error().WithContext("installed.json"));
    }
    return std::optional<ReleaseManifest>(*std::move(Installed));
}

core::Result<void> Installation::WriteInstalled(const ReleaseManifest& Installed) const {
    const std::string Text = WriteReleaseManifest(Installed);
    return platform::WriteFileAtomic(
        Root / "installed.json",
        std::span(reinterpret_cast<const u8*>(Text.data()), Text.size())
    );
}

core::Result<u32> Installation::InstallPack(
    const ReleaseManifest& Latest,
    const ReleasePack& Pack,
    const fs::path& Archive
) const {
    core::Result<std::optional<ReleaseManifest>> Read = ReadInstalled();
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    ReleaseManifest Installed;
    if (Read->has_value()) {
        Installed = **std::move(Read);
    } else {
        // Has no version until FinishUpdate: an unfinished first install.
        Installed = Latest;
        Installed.Version.clear();
        Installed.Packs.clear();
    }
    const fs::path Staging = GetDownloadFolder() / "unpacked";
    if (core::Result<void> Unpacked = platform::UnpackArchive(Archive, Staging); !Unpacked) {
        return core::Fail(std::move(Unpacked).error());
    }

    const fs::path EngineFolder = GetEngineFolder();
    const fs::path KeptFolder = GetKeptChangesFolder() / platform::LocalTimeStampForFileName();
    // Of every pack: a file may have moved here from another one.
    const HashByPath OldHashes = MapHashes(Installed);
    u32 KeptCount = 0;
    for (const ReleaseFile& File : Pack.Files) {
        const fs::path Relative = platform::Utf8ToPath(File.Path);
        // The new hash is known too: an update that stopped halfway already moved some new files in.
        std::vector<std::string_view> Known{File.Sha256};
        if (const auto Found = OldHashes.find(File.Path); Found != OldHashes.end()) {
            Known.push_back(Found->second);
        }
        core::Result<bool> Kept = KeepIfChanged(EngineFolder / Relative, KeptFolder / Relative, Known);
        if (!Kept) {
            return core::Fail(std::move(Kept).error());
        }
        KeptCount += *Kept ? 1U : 0U;
        if (core::Result<void> Moved = MoveFile(Staging / Relative, EngineFolder / Relative); !Moved) {
            return core::Fail(std::move(Moved).error());
        }
    }
    std::optional<ReleasePack> Old;
    if (const ReleasePack* Found = FindPack(Installed, Pack.Name); Found != nullptr) {
        Old = *Found;
    }
    std::erase_if(Installed.Packs, [&Pack](const ReleasePack& Entry) {
        return Entry.Name == Pack.Name;
    });
    Installed.Packs.push_back(Pack);
    if (Old.has_value()) {
        // A file that moves to a pack still to be installed goes too: that pack brings it.
        core::Result<u32> Kept = RemoveOldFiles(*Old, ListPaths(Installed), EngineFolder, KeptFolder);
        if (!Kept) {
            return Kept;
        }
        KeptCount += *Kept;
    }
    if (core::Result<void> Written = WriteInstalled(Installed); !Written) {
        return core::Fail(std::move(Written).error());
    }
    std::error_code Error;
    fs::remove_all(Staging, Error);
    return KeptCount;
}

core::Result<u32> Installation::FinishUpdate(ReleaseManifest Release, const ProductNames& Products) const {
    core::Result<std::optional<ReleaseManifest>> Read = ReadInstalled();
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    const ReleaseManifest Installed = Read->value_or(ReleaseManifest{});
    std::erase_if(Release.Packs, [&Release, &Products](const ReleasePack& Pack) {
        return !IsPackNeeded(Release, Pack.Name, Products);
    });
    const std::set<std::string_view> StillUsed = ListPaths(Release);
    const fs::path KeptFolder = GetKeptChangesFolder() / platform::LocalTimeStampForFileName();
    u32 KeptCount = 0;
    for (const ReleasePack& Pack : Installed.Packs) {
        if (FindPack(Release, Pack.Name) != nullptr) {
            continue;
        }
        core::Result<u32> Kept = RemoveOldFiles(Pack, StillUsed, GetEngineFolder(), KeptFolder);
        if (!Kept) {
            return Kept;
        }
        KeptCount += *Kept;
    }
    if (core::Result<void> Written = WriteInstalled(Release); !Written) {
        return core::Fail(std::move(Written).error());
    }
    std::error_code Error;
    fs::remove_all(GetDownloadFolder(), Error);
    return KeptCount;
}

core::Result<u32> Installation::MarkDamagedPacks() const {
    core::Result<std::optional<ReleaseManifest>> Read = ReadInstalled();
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    if (!Read->has_value()) {
        return 0U;
    }
    ReleaseManifest Installed = **std::move(Read);
    u32 DamagedCount = 0;
    for (ReleasePack& Pack : Installed.Packs) {
        const bool IsDamaged = std::ranges::any_of(Pack.Files, [this](const ReleaseFile& File) {
            const core::Result<std::string> Hash =
                platform::Sha256HexOfFile(GetEngineFolder() / platform::Utf8ToPath(File.Path));
            return !Hash || *Hash != File.Sha256;
        });
        if (IsDamaged) {
            // The hash of no archive, so the pack counts as missing.
            Pack.Archive.Sha256.assign(Pack.Archive.Sha256.size(), '0');
            ++DamagedCount;
        }
    }
    if (DamagedCount > 0) {
        if (core::Result<void> Written = WriteInstalled(Installed); !Written) {
            return core::Fail(std::move(Written).error());
        }
    }
    return DamagedCount;
}

core::Result<u32> Installation::RemoveInstalledFiles() const {
    core::Result<std::optional<ReleaseManifest>> Read = ReadInstalled();
    if (!Read) {
        return core::Fail(std::move(Read).error());
    }
    u32 KeptCount = 0;
    if (Read->has_value()) {
        const fs::path KeptFolder = GetKeptChangesFolder() / platform::LocalTimeStampForFileName();
        for (const ReleasePack& Pack : (*Read)->Packs) {
            core::Result<u32> Kept = RemoveOldFiles(Pack, {}, GetEngineFolder(), KeptFolder);
            if (!Kept) {
                return Kept;
            }
            KeptCount += *Kept;
        }
    }
    std::error_code Error;
    fs::remove_all(GetDownloadFolder(), Error);
    fs::remove_all(GetEngineFolder() / "shader_cache", Error);
    // What the Editor's AI chat downloaded (plana::agent::AiAgentInstaller).
    fs::remove_all(GetEngineFolder() / "ai_agents", Error);
    if (core::Result<void> Removed = RemoveFile(Root / "installed.json"); !Removed) {
        return core::Fail(std::move(Removed).error());
    }
    RemoveEmptyFolders(GetEngineFolder(), Root);
    return KeptCount;
}

bool Installation::IsAnyProductRunning(const ReleaseManifest& Installed) const {
    return std::ranges::any_of(Installed.Products, [this](const ReleaseProduct& Product) {
        const fs::path Executable = GetEngineFolder() / platform::Utf8ToPath(Product.Executable);
        std::error_code Error;
        // The system refuses to open the file of a running program for writing.
        return fs::exists(Executable, Error) &&
            !std::fstream(Executable, std::ios::in | std::ios::out | std::ios::binary).is_open();
    });
}

const ReleaseProduct* FindInstalledProduct(const std::optional<ReleaseManifest>& Installed, std::string_view Name) {
    if (!Installed.has_value()) {
        return nullptr;
    }
    const ReleaseProduct* Product = FindProduct(*Installed, Name);
    const bool IsComplete =
        Product != nullptr && std::ranges::all_of(Product->Packs, [&Release = *Installed](const std::string& Pack) {
            return FindPack(Release, Pack) != nullptr;
        });
    return IsComplete ? Product : nullptr;
}

ProductNames ListChosenProducts(const std::optional<ReleaseManifest>& Installed, const ReleaseManifest& Latest) {
    // Launchers from before products could be chosen installed all of them and recorded no packs of products.
    const bool HasEverything =
        Installed.has_value() && std::ranges::all_of(Installed->Products, [](const ReleaseProduct& Product) {
            return Product.Packs.empty();
        });
    ProductNames Chosen;
    for (const ReleaseProduct& Product : Latest.Products) {
        if (HasEverything || FindInstalledProduct(Installed, Product.Name) != nullptr) {
            Chosen.insert(Product.Name);
        }
    }
    return Chosen;
}

std::vector<const ReleasePack*> ListMissingPacks(
    const std::optional<ReleaseManifest>& Installed,
    const ReleaseManifest& Latest,
    const ProductNames& Products
) {
    std::vector<const ReleasePack*> Missing;
    for (const ReleasePack& Pack : Latest.Packs) {
        if (!IsPackNeeded(Latest, Pack.Name, Products)) {
            continue;
        }
        const ReleasePack* Present = Installed.has_value() ? FindPack(*Installed, Pack.Name) : nullptr;
        if (Present == nullptr || Present->Archive.Sha256 != Pack.Archive.Sha256) {
            Missing.push_back(&Pack);
        }
    }
    return Missing;
}

}  // namespace plana::launcher
