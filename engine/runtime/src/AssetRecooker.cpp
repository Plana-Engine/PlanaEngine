#include "AssetRecooker.h"

#include <algorithm>
#include <array>
#include <map>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/ByteIo.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/FileUtility.h"

namespace plana::runtime {

namespace {

constexpr f64 ScanIntervalMs = 500.0;
constexpr std::string_view MaterialSuffix = ".material.json";
// Files beside a model, named like it, that its cook reads.
constexpr std::array<std::string_view, 2> ModelSidecarSuffixes = {".cook.json", ".avatar.json"};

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
    const std::optional<core::Json> Parsed = Bytes ? core::Json::Parse(core::AsText(*Bytes)) : std::nullopt;
    return Parsed.has_value() && Parsed->Find("parent") != nullptr;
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

// Every source whose cook reads Changed, itself included.
void AddSourcesReading(
    const std::filesystem::path& Root,
    const FileStamps& Files,
    const std::string& Changed,
    std::set<std::string>& OutSources
) {
    if (FindGameCookKey(Changed).has_value()) {
        OutSources.insert(Changed);
    }
    for (const auto& [File, Stamp] : Files) {
        if (IsModelSource(File)) {
            const std::string Stem = File.substr(0, File.rfind('.'));
            const bool Sidecar = std::ranges::any_of(ModelSidecarSuffixes, [&](std::string_view Suffix) {
                return Changed.size() == Stem.size() + Suffix.size() && Changed.starts_with(Stem) &&
                    Changed.ends_with(Suffix);
            });
            if (Sidecar || (File.ends_with(".gltf") && !Changed.ends_with(".json") && GltfNames(Root, File, Changed))) {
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
            AddSourcesReading(Root, Now, File, ChangedSources);
        }
        LastSeen = std::move(Now);
    }
};

AssetRecooker::AssetRecooker(std::filesystem::path InContentDirectory, core::JobSystem& InJobs)
    : ContentDirectory(std::move(InContentDirectory))
    , Jobs(InJobs)
    , Scan(std::make_shared<SourceScan>()) {
    Scan->Root = ContentDirectory;
    Scan->Cooked = ReadFileStamps(ContentDirectory);
}

bool AssetRecooker::Update() {
    const bool Cooked = FinishCook();
    if (ScanJob.IsComplete()) {
        Waiting.merge(std::exchange(Scan->ChangedSources, {}));
        if (ScanTimer.ElapsedMs() >= ScanIntervalMs) {
            ScanTimer.Reset();
            ScanJob = Jobs.Dispatch([Shared = Scan] {
                Shared->Run();
            });
        }
    }
    if (!Cooking.has_value() && !Waiting.empty()) {
        StartNextCook();
    }
    return Cooked;
}

bool AssetRecooker::FinishCook() {
    if (!Cooking.has_value()) {
        return false;
    }
    const std::optional<core::Result<core::Json>> Report = Cooking->TryGetReport();
    if (!Report.has_value()) {
        return false;
    }
    Cooking.reset();
    if (!*Report) {
        KeepOldAsset(Report->error());
        return false;
    }
    ++CookedCount;
    FailureBySource.erase(CookingSource);
    PLANA_LOG_INFO("Cooked the changed '{}'", CookingSource);
    return true;
}

void AssetRecooker::KeepOldAsset(const core::Error& Problem) {
    FailureBySource.insert_or_assign(CookingSource, Problem.Message);
    PLANA_LOG_WARN("'{}' changed but keeps its old cooked asset: {}", CookingSource, Problem.Message);
}

void AssetRecooker::StartNextCook() {
    CookingSource = std::move(Waiting.extract(Waiting.begin()).value());
    const std::filesystem::path Source = ContentDirectory / platform::Utf8ToPath(CookingSource);
    const std::optional<std::string> Key = FindGameCookKey(CookingSource);
    std::error_code Error;
    if (!Key.has_value() || !std::filesystem::is_regular_file(Source, Error)) {
        return;
    }
    core::Result<CookProcess> Started = CookProcess::Start(Source, ContentDirectory / "cooked", *Key);
    if (!Started) {
        KeepOldAsset(Started.error());
        return;
    }
    Cooking.emplace(std::move(*Started));
}

core::Json AssetRecooker::Inspect() const {
    core::Json Failed = core::Json::MakeArray();
    for (const auto& [Source, Message] : FailureBySource) {
        Failed.PushBack({{"source", Source}, {"error", Message}});
    }
    return core::Json{
        {"cooking", Cooking.has_value() ? core::Json(CookingSource) : core::Json()},
        {"waiting", static_cast<u64>(Waiting.size())},
        {"cooked", CookedCount},
        {"failed", std::move(Failed)},
    };
}

}  // namespace plana::runtime
