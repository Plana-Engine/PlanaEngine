#include "AssetRecooker.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <map>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/AssetPath.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/FileUtility.h"

namespace plana::runtime {

namespace {

constexpr std::string_view MaterialSuffix = ".material.json";
// Added to the name of a model or an image, it names the file beside it that its cook reads.
constexpr std::string_view SidecarSuffix = ".cook.json";

using FileStamps = std::map<std::string, platform::FileStamp, std::less<>>;

[[nodiscard]] bool IsSourceFolder(const std::filesystem::path& FolderOrFile) {
    return FolderOrFile != "cooked" && FolderOrFile != "local";
}

[[nodiscard]] FileStamps ReadFileStamps(const std::filesystem::path& Root) {
    FileStamps Stamps;
    std::error_code Error;
    std::filesystem::recursive_directory_iterator Entry(Root, Error);
    while (!Error && Entry != std::filesystem::recursive_directory_iterator{}) {
        const std::string Path = platform::PathToUtf8(Entry->path().lexically_relative(Root));
        std::error_code EntryError;
        if (Entry->is_directory(EntryError)) {
            if (Entry.depth() == 0 && !IsSourceFolder(Entry->path().filename())) {
                Entry.disable_recursion_pending();
            }
        } else if (const std::optional<platform::FileStamp> Stamp = platform::ReadFileStamp(*Entry)) {
            Stamps.emplace(Path, *Stamp);
        }
        Entry.increment(Error);
    }
    return Stamps;
}

[[nodiscard]] bool HasParentMaterial(const std::filesystem::path& Material) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Material);
    return Bytes && core::Json::Parse(core::AsText(*Bytes)).value_or(core::Json()).Contains("parent");
}

[[nodiscard]] bool GltfNames(const std::filesystem::path& Root, const std::string& Gltf, const std::string& File) {
    const core::Result<std::vector<std::string>> Named = ListGltfFiles(Root / platform::Utf8ToPath(Gltf));
    if (!Named) {
        return false;
    }
    const std::filesystem::path Folder = platform::Utf8ToPath(Gltf).parent_path();
    return std::ranges::any_of(*Named, [&](const std::string& Name) {
        return (Folder / platform::Utf8ToPath(Name)).lexically_normal() == platform::Utf8ToPath(File);
    });
}

// An .fbx finds its images by name in its folder and below, so any image there may be one of them.
[[nodiscard]] bool FbxMayRead(std::string_view Fbx, std::string_view File) {
    constexpr std::array<std::string_view, 4> ImageExtensions = {".png", ".jpg", ".jpeg", ".tga"};
    const std::string Extension = core::ToLowerAscii(platform::PathToUtf8(platform::Utf8ToPath(File).extension()));
    return std::ranges::contains(ImageExtensions, Extension) && File.starts_with(Fbx.substr(0, Fbx.rfind('/') + 1u));
}

// Every source whose cook reads Changed, itself included.
void AddSourcesReading(
    const AssetRecooker::IsCookedFunction& IsCooked,
    const std::filesystem::path& Root,
    const FileStamps& Files,
    const std::string& Changed,
    std::set<std::string>& OutSources
) {
    if (IsCooked(Changed)) {
        OutSources.insert(Changed);
    }
    for (const std::string_view Suffix : {core::TerrainHeightsSuffix, core::TerrainLayersSuffix}) {
        if (Changed.ends_with(Suffix)) {
            const std::string Terrain =
                Changed.substr(0, Changed.size() - Suffix.size()) + std::string(core::TerrainFileSuffix);
            if (Files.contains(Terrain)) {
                OutSources.insert(Terrain);
            }
        }
    }
    for (const auto& [File, Stamp] : Files) {
        if (!File.ends_with(MaterialSuffix) && IsCooked(File)) {
            const bool Sidecar = Changed == File + std::string(SidecarSuffix);
            const bool Companion =
                (File.ends_with(".gltf") && !Changed.ends_with(".json") && GltfNames(Root, File, Changed)) ||
                (core::ToLowerAscii(File).ends_with(".fbx") && FbxMayRead(File, Changed));
            if (Sidecar || Companion) {
                OutSources.insert(File);
            }
        } else if (
            Changed.ends_with(MaterialSuffix) && File.ends_with(MaterialSuffix) &&
            HasParentMaterial(Root / platform::Utf8ToPath(File))
        ) {
            OutSources.insert(File);
        }
    }
}

// The sources as they were when what is beside this file was cooked, so changes made while nothing ran are found.
constexpr std::string_view StampFile = "cooked/source_stamps.json";

[[nodiscard]] std::optional<FileStamps> LoadStamps(const std::filesystem::path& Root) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(Root / StampFile);
    const core::Result<core::Json> Parsed = Bytes ? core::Json::Parse(core::AsText(*Bytes)) : core::Fail(Bytes.error());
    if (!Parsed || !Parsed->IsObject()) {
        return std::nullopt;
    }
    FileStamps Stamps;
    for (const auto& [Path, Stamp] : Parsed->Members()) {
        const core::Json* const Time = Stamp.Find("time");
        const core::Json* const Size = Stamp.Find("size");
        if (Time != nullptr && Size != nullptr) {
            const std::filesystem::file_time_type::duration Since(Time->AsI64().value_or(0));
            Stamps[Path] = {
                .WriteTime = std::filesystem::file_time_type(Since),
                .SizeBytes = Size->AsU64().value_or(0u),
            };
        }
    }
    return Stamps;
}

void SaveStamps(const std::filesystem::path& Root, const FileStamps& Stamps) {
    core::Json Files = core::Json::MakeObject();
    for (const auto& [Path, Stamp] : Stamps) {
        Files[Path] = core::Json{
            {"time", static_cast<i64>(Stamp.WriteTime.time_since_epoch().count())},
            {"size", Stamp.SizeBytes},
        };
    }
    if (const core::Result<void> Written =
            platform::WriteFileAtomic(Root / StampFile, core::TextBytes(core::ToCompactJsonText(Files)));
        !Written) {
        PLANA_LOG_WARN("Changes made while nothing runs will not be cooked: {}", Written.error().Message);
    }
}

}  // namespace

struct AssetRecooker::SourceScan {
    using Clock = std::chrono::steady_clock;

    std::filesystem::path Root;
    IsCookedFunction IsCooked;
    FileStamps Known;
    bool StampsChanged = false;
    platform::FolderChanges Changes;
    std::set<std::string> ChangedSources;
    std::map<std::string, Clock::time_point> Missing;

    void Run() {
        PLANA_PROFILE_SCOPE("AssetRecooker::Scan");
        const platform::FolderChanges Told = std::exchange(Changes, {});
        if (Told.AnyFile) {
            const FileStamps Now = ReadFileStamps(Root);
            for (const auto& [File, Stamp] : Now) {
                Look(File, Stamp);
            }
            for (const auto& [File, Stamp] : Known) {
                if (!Now.contains(File)) {
                    Missing.try_emplace(File, Clock::now());
                }
            }
        }
        for (const std::filesystem::path& Changed : Told.Files) {
            const std::filesystem::path File = Changed.lexically_relative(Root);
            if (IsSourceFolder(*File.begin())) {
                Look(platform::PathToUtf8(File), platform::ReadFileStamp(Changed));
            }
        }
    }

    [[nodiscard]] std::vector<std::string> TakeDeletedSources() {
        // A program that saves may take the file away for a moment.
        constexpr std::chrono::seconds SavingTime{1};
        std::vector<std::string> Deleted;
        std::erase_if(Missing, [&](const auto& Each) {
            const auto& [File, Since] = Each;
            if (Clock::now() - Since < SavingTime) {
                return false;
            }
            std::error_code Error;
            if (!std::filesystem::exists(Root / platform::Utf8ToPath(File), Error)) {
                Known.erase(File);
                StampsChanged = true;
                if (IsCooked(File)) {
                    Deleted.push_back(File);
                }
            }
            return true;
        });
        return Deleted;
    }

private:
    void Look(const std::string& File, const std::optional<platform::FileStamp>& Stamp) {
        if (!Stamp) {
            // A folder that is moved away is told by its own name only.
            for (const auto& [Name, Last] : Known) {
                if (Name == File || Name.starts_with(File + "/")) {
                    Missing.try_emplace(Name, Clock::now());
                }
            }
            return;
        }
        const auto Before = Known.find(File);
        if (Before != Known.end() && Before->second == *Stamp) {
            return;
        }
        Known.insert_or_assign(File, *Stamp);
        StampsChanged = true;
        AddSourcesReading(IsCooked, Root, Known, File, ChangedSources);
    }
};

AssetRecooker::AssetRecooker(
    const std::filesystem::path& InContentDirectory,
    std::string_view InContentRoot,
    IsCookedFunction InIsCooked,
    core::JobSystem& InJobs
)
    : ContentDirectory(InContentDirectory.lexically_normal())
    , ContentRoot(InContentRoot)
    , IsCooked(std::move(InIsCooked))
    , Jobs(InJobs)
    , Scan(std::make_shared<SourceScan>()) {
    // Watched first: a write that comes in between then still shows up as a change.
    Folder.Watch(ContentDirectory);
    Scan->Root = ContentDirectory;
    Scan->IsCooked = IsCooked;
    std::optional<FileStamps> Known = LoadStamps(ContentDirectory);
    Scan->StampsChanged = !Known.has_value();
    Scan->Changes.AnyFile = Known.has_value();
    Scan->Known = Known.has_value() ? *std::move(Known) : ReadFileStamps(ContentDirectory);
}

std::optional<AssetRecooker::Outcome> AssetRecooker::Update() {
    if (ScanJob.IsComplete()) {
        Waiting.merge(std::exchange(Scan->ChangedSources, {}));
        for (const std::string& Source : Scan->TakeDeletedSources()) {
            PLANA_LOG_WARN(
                "'{}{}' was deleted: this computer still shows its cooked copy, and another one has none",
                ContentRoot,
                Source
            );
        }
        KeepStamps();
        if (Scan->Changes.IsEmpty()) {
            Scan->Changes = Folder.TakeChanges();
        }
        if (!Scan->Changes.IsEmpty()) {
            ScanJob = Jobs.Dispatch([Shared = Scan] {
                Shared->Run();
            });
        }
    }
    return Cooking.has_value() ? FinishCook() : StartNextCook();
}

void AssetRecooker::RetryFailed() {
    Waiting.insert(FailedSources.begin(), FailedSources.end());
}

void AssetRecooker::KeepStamps() {
    std::error_code Error;
    if (!Scan->StampsChanged || !Waiting.empty() || Cooking.has_value() ||
        !std::filesystem::is_directory(ContentDirectory / "cooked", Error)) {
        return;
    }
    Scan->StampsChanged = false;
    FileStamps Stamps = Scan->Known;
    for (const std::string& Source : FailedSources) {
        Stamps.erase(Source);
    }
    SaveStamps(ContentDirectory, Stamps);
}

std::optional<AssetRecooker::Outcome> AssetRecooker::FinishCook() {
    if (!Cooking.has_value()) {
        return std::nullopt;
    }
    std::optional<core::Result<core::Json>> Report = Cooking->TryGetReport();
    if (!Report.has_value()) {
        return std::nullopt;
    }
    Cooking.reset();
    if (!*Report) {
        FailedSources.insert(CookingSource);
        return Outcome{.Source = CookingSource, .Cooked = core::Fail(std::move(*Report).error())};
    }
    FailedSources.erase(CookingSource);
    ++CookedCount;
    return Outcome{.Source = CookingSource, .Cooked = {}};
}

std::optional<AssetRecooker::Outcome> AssetRecooker::StartNextCook() {
    if (Waiting.empty()) {
        return std::nullopt;
    }
    CookingSource = std::move(Waiting.extract(Waiting.begin()).value());
    const std::filesystem::path Source = ContentDirectory / platform::Utf8ToPath(CookingSource);
    std::error_code Error;
    if (!IsCooked(CookingSource) || !std::filesystem::is_regular_file(Source, Error)) {
        return std::nullopt;
    }
    core::Result<CookProcess> Started =
        CookProcess::Start(Source, ContentDirectory / "cooked", ContentRoot + CookingSource);
    if (!Started) {
        FailedSources.insert(CookingSource);
        return Outcome{.Source = CookingSource, .Cooked = core::Fail(std::move(Started).error())};
    }
    Cooking.emplace(std::move(*Started));
    return std::nullopt;
}

core::Json AssetRecooker::Inspect() const {
    return core::Json{
        {"cooking", Cooking.has_value() ? core::Json(CookingSource) : core::Json()},
        {"waiting", static_cast<u64>(Waiting.size())},
        {"cooked", CookedCount},
    };
}

}  // namespace plana::runtime
