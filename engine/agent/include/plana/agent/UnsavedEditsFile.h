#pragma once

#include <chrono>
#include <filesystem>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::agent {

class UndoStack;

// A copy on disk of the edits no content file has yet (scene edits, tunings, material looks, particle effects), so a
// crash does not lose them. A run that ends normally deletes it, so a file found at the start is what a crashed run
// left over.
class UnsavedEditsFile {
public:
    using TimePoint = std::chrono::steady_clock::time_point;

    static constexpr std::chrono::milliseconds WriteInterval{1000};

    struct Leftover {
        std::string ScenePath;
        core::Json SceneEdits;
        core::Json Tunings;
        core::Json Materials;
        core::Json ParticleEffects = core::Json::MakeObject();

        [[nodiscard]] usize CountEntities() const;
    };

    // Keeps the edits in InFile from now on. Without it (headless runs) nothing is kept.
    void Open(std::filesystem::path InFile);
    // The normal end of a run. Leftovers nobody answered for stay for the next one.
    void Close();
    // The end of a run that failed: writes the edits as they are now and leaves the file, which Close then keeps.
    void LeaveForNextRun(const runtime::Runtime& SourceRuntime, const UndoStack& Undo);

    // Writes the file when the edits changed, at most once per WriteInterval, and never over leftovers.
    // CommandsRun: EditorCommandRegistry's count; edits come only from commands.
    void Update(const runtime::Runtime& SourceRuntime, const UndoStack& Undo, u64 CommandsRun, TimePoint Now);

    [[nodiscard]] const std::optional<Leftover>& GetLeftover() const noexcept {
        return Found;
    }
    // Opens the leftovers' scene with its edits, still unsaved. A failure keeps the leftovers.
    [[nodiscard]] core::Result<core::Json> RestoreLeftover(runtime::Runtime& TargetRuntime);
    void DiscardLeftover();

private:
    struct Snapshot {
        u64 SceneGeneration = 0;
        u64 FileRevision = 0;
        u64 CommandsRun = 0;

        [[nodiscard]] bool operator==(const Snapshot&) const = default;
    };

    [[nodiscard]] core::Json Describe(const runtime::Runtime& SourceRuntime) const;
    void WriteEdits(const runtime::Runtime& SourceRuntime, const UndoStack& Undo);
    void Write(const std::string& Text);

    std::filesystem::path File;
    std::optional<Leftover> Found;
    // Every tuning a command changed in this run, saved since or not.
    std::set<std::string, std::less<>> ChangedTunings;
    std::optional<Snapshot> Seen;
    bool Changed = false;
    TimePoint NextWrite;
    std::string Written;
};

}  // namespace plana::agent
