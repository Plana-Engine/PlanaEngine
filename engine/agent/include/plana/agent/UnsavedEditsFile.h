#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

// A copy on disk of the edits no content file has yet (scene edits, tunings, material looks, particle effects), so a
// crash does not lose them. A run that ends normally deletes it, so a file found at the start is what a crashed run,
// or one that restarted, left over.
class UnsavedEditsFile {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    static constexpr std::chrono::milliseconds WriteInterval{1000};

    struct Leftover {
        std::filesystem::path File;
        std::string ScenePath;
        core::Json SceneEdits;
        core::Json Tunings;
        core::Json Materials;
        core::Json ParticleEffects = core::Json::MakeObject();

        [[nodiscard]] usize CountEntities() const;
    };

    [[nodiscard]] static core::Result<Leftover> Read(const std::filesystem::path& File);
    // InFile, where there is one, and those put off from it.
    [[nodiscard]] static std::vector<std::filesystem::path> ListKept(const std::filesystem::path& InFile);

    // Keeps the edits in InFile from now on. Without it (headless runs) nothing is kept.
    void Open(std::filesystem::path InFile);
    // Offers these too, one after another. Marks: what keeps other Editors off them until they are answered.
    void OfferAlso(std::vector<std::filesystem::path> Files, std::vector<platform::ExclusiveFileLock> Marks);
    // The normal end of a run. Leftovers nobody answered for stay for the next one.
    void Close();
    [[nodiscard]] const std::filesystem::path& GetFile() const noexcept {
        return File;
    }
    // The end of a run that failed or starts again: writes the edits as they are now and leaves the file for the next
    // one.
    void LeaveForNextRun(const runtime::Runtime& SourceRuntime);
    // The run goes on with the leftovers' edits already in it.
    void TakeLeftoverAsLive() noexcept {
        Found.reset();
    }

    // Writes the file when the edits changed, at most once per WriteInterval, and never over leftovers.
    // CommandsRun: EditorCommandRegistry's count; edits come only from commands.
    void Update(const runtime::Runtime& SourceRuntime, u64 CommandsRun, TimePoint Now);

    // The file of the last run that could not be read, once, for the person; empty for none.
    [[nodiscard]] std::string TakeUnreadable() noexcept {
        return std::exchange(Unreadable, {});
    }
    [[nodiscard]] const std::optional<Leftover>& TryGetLeftover() const noexcept {
        return Found;
    }
    // Opens the leftovers' scene with its edits, still unsaved. A failure keeps the leftovers. Others wait for the next
    // run, which has room for another scene.
    [[nodiscard]] core::Result<core::Json> RestoreLeftover(runtime::Runtime& TargetRuntime);
    void DiscardLeftover();
    // Goes on without an answer: the next run offers them again.
    void PutOffLeftover();

private:
    struct Snapshot {
        u64 SceneGeneration = 0;
        u64 FileRevision = 0;
        u64 CommandsRun = 0;

        [[nodiscard]] bool operator==(const Snapshot&) const = default;
    };

    [[nodiscard]] core::Result<void> WriteUnsaved(const runtime::Runtime& SourceRuntime);
    [[nodiscard]] core::Result<void> Write(const std::string& Text);
    void OfferNext();

    std::filesystem::path File;
    std::optional<Leftover> Found;
    std::string Unreadable;
    std::vector<std::filesystem::path> Others;
    std::vector<platform::ExclusiveFileLock> OtherMarks;
    std::optional<Snapshot> Seen;
    bool Changed = false;
    TimePoint NextWrite;
    std::string Written;
    // Why the last write failed; empty after one that worked.
    std::string WriteProblem;
};

}  // namespace plana::agent
