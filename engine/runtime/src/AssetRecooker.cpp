#include "AssetRecooker.h"

#include <algorithm>
#include <array>
#include <map>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/AsciiText.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Profiler.h"
#include "plana/platform/FileUtility.h"

namespace plana::runtime {

namespace {

constexpr f64 ScanIntervalMs = 500.0;
constexpr std::string_view MaterialSuffix = ".material.json";
// A file beside a model or an image, named like it, that its cook reads.
constexpr std::string_view SidecarSuffix = ".cook.json";

struct FileStamp {
    std::filesystem::file_time_type WriteTime{};
    u64 SizeBytes = 0;

    bool operator==(const FileStamp&) const = default;
};

using FileStamps = std::map<std::string, FileStamp, std::less<>>;

[[nodiscard]] FileStamps ReadFileStamps(const std::filesystem::path& Root) {
    FileStamps Stamps;
    std::error_code Error;
    std::filesystem::recursive_directory_iterator Entry(Root, Error);
    while (!Error && Entry != std::filesystem::recursive_directory_iterator{}) {
        const std::string Path = platform::PathToUtf8(Entry->path().lexically_relative(Root));
        std::error_code EntryError;
        if (Entry->is_directory(EntryError)) {
            if (Path == "cooked" || Path == "local") {
                Entry.disable_recursion_pending();
            }
        } else if (Entry->is_regular_file(EntryError)) {
            const FileStamp Stamp{
                .WriteTime = Entry->last_write_time(EntryError),
                .SizeBytes = Entry->file_size(EntryError),
            };
            if (!EntryError) {
                Stamps.emplace(Path, Stamp);
            }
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
    const AssetRecooker::FindCookKeyFunction& FindCookKey,
    const std::filesystem::path& Root,
    const FileStamps& Files,
    const std::string& Changed,
    std::set<std::string>& OutSources
) {
    if (FindCookKey(Changed).has_value()) {
        OutSources.insert(Changed);
    }
    for (const auto& [File, Stamp] : Files) {
        if (!File.ends_with(MaterialSuffix) && FindCookKey(File).has_value()) {
            const std::string Stem = File.substr(0, File.rfind('.'));
            const bool Sidecar = Changed.size() == Stem.size() + SidecarSuffix.size() && Changed.starts_with(Stem) &&
                Changed.ends_with(SidecarSuffix);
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

}  // namespace

struct AssetRecooker::SourceScan {
    std::filesystem::path Root;
    FindCookKeyFunction FindCookKey;
    FileStamps Cooked;
    FileStamps LastSeen;
    std::set<std::string> ChangedSources;

    void Run() {
        PLANA_PROFILE_SCOPE("AssetRecooker::Scan");
        FileStamps Now = ReadFileStamps(Root);
        for (const auto& [File, Stamp] : Now) {
            const auto Known = Cooked.find(File);
            if (Known != Cooked.end() && Known->second == Stamp) {
                continue;
            }
            // A file that still changes between two looks is being written.
            const auto Before = LastSeen.find(File);
            if (Before == LastSeen.end() || Before->second != Stamp) {
                continue;
            }
            Cooked[File] = Stamp;
            AddSourcesReading(FindCookKey, Root, Now, File, ChangedSources);
        }
        LastSeen = std::move(Now);
    }
};

AssetRecooker::AssetRecooker(
    std::filesystem::path InContentDirectory,
    FindCookKeyFunction InFindCookKey,
    core::JobSystem& InJobs
)
    : ContentDirectory(std::move(InContentDirectory))
    , FindCookKey(std::move(InFindCookKey))
    , Jobs(InJobs)
    , Scan(std::make_shared<SourceScan>()) {
    Scan->Root = ContentDirectory;
    Scan->FindCookKey = FindCookKey;
    Scan->Cooked = ReadFileStamps(ContentDirectory);
}

std::optional<AssetRecooker::Outcome> AssetRecooker::Update() {
    if (ScanJob.IsComplete()) {
        Waiting.merge(std::exchange(Scan->ChangedSources, {}));
        if (ScanTimer.ElapsedMs() >= ScanIntervalMs) {
            ScanTimer.Reset();
            ScanJob = Jobs.Dispatch([Shared = Scan] {
                Shared->Run();
            });
        }
    }
    return Cooking.has_value() ? FinishCook() : StartNextCook();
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
        return Outcome{.Source = CookingSource, .Cooked = core::Fail(std::move(*Report).error())};
    }
    ++CookedCount;
    return Outcome{.Source = CookingSource, .Cooked = {}};
}

std::optional<AssetRecooker::Outcome> AssetRecooker::StartNextCook() {
    if (Waiting.empty()) {
        return std::nullopt;
    }
    CookingSource = std::move(Waiting.extract(Waiting.begin()).value());
    const std::filesystem::path Source = ContentDirectory / platform::Utf8ToPath(CookingSource);
    const std::optional<std::string> Key = FindCookKey(CookingSource);
    std::error_code Error;
    if (!Key.has_value() || !std::filesystem::is_regular_file(Source, Error)) {
        return std::nullopt;
    }
    core::Result<CookProcess> Started = CookProcess::Start(Source, ContentDirectory / "cooked", *Key);
    if (!Started) {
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
