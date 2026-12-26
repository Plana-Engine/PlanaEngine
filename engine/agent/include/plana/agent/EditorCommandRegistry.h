#pragma once

#include <atomic>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/agent/EditSource.h"
#include "plana/agent/UndoStack.h"
#include "plana/agent/UnsavedEditsFile.h"
#include "plana/agent/UnsavedWork.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/ContentCheck.h"

namespace plana::runtime {
class Runtime;
}

namespace plana::world {
class World;
}

namespace plana::agent {

class EditorCommandRegistry;
class SceneRecorder;
struct SceneRecording;

struct RebuildRestartOptions {
    bool Fresh = false;
};

class AgentSessionClaim {
public:
    [[nodiscard]] u64 MakeConnectionId() noexcept {
        return NextConnectionId.fetch_add(1, std::memory_order_relaxed);
    }
    [[nodiscard]] bool TryTake(u64 ConnectionId) noexcept {
        u64 Free = 0;
        return Holder.compare_exchange_strong(Free, ConnectionId, std::memory_order_acq_rel);
    }
    void Release(u64 ConnectionId) noexcept {
        u64 Held = ConnectionId;
        Holder.compare_exchange_strong(Held, 0, std::memory_order_acq_rel);
    }

private:
    std::atomic<u64> Holder{0};
    std::atomic<u64> NextConnectionId{1};
};

class RebuildRestartSwitch {
public:
    void SetAvailable(bool InAvailable) noexcept {
        Available = InAvailable;
        if (!Available) {
            Requested.reset();
        }
    }
    [[nodiscard]] bool IsAvailable() const noexcept {
        return Available;
    }
    void Request(RebuildRestartOptions Options) noexcept {
        if (Available) {
            Requested = Options;
        }
    }
    [[nodiscard]] std::optional<RebuildRestartOptions> TakeRequest() noexcept {
        return std::exchange(Requested, std::nullopt);
    }

private:
    bool Available = false;
    std::optional<RebuildRestartOptions> Requested;
};

enum class EditorCommandKind : u8 {
    Query,
    Edit,
    Control,
};

[[nodiscard]] const char* EditorCommandKindToString(EditorCommandKind Kind) noexcept;

using EditorCommandHandler = core::Result<core::Json> (*)(EditorCommandRegistry& Commands, const core::Json& Params);

struct EditorCommand {
    EditorCommandKind Kind = EditorCommandKind::Control;
    std::string_view Name;
    EditorCommandHandler Run = nullptr;
    std::string Description;
    bool ForEditorOnly = false;
    core::Json InputSchema;
};

class EditorCommandRegistry {
public:
    explicit EditorCommandRegistry(runtime::Runtime& InRuntime) noexcept;
    ~EditorCommandRegistry();

    EditorCommandRegistry(const EditorCommandRegistry&) = delete;
    EditorCommandRegistry& operator=(const EditorCommandRegistry&) = delete;

    [[nodiscard]] runtime::Runtime& GetRuntime() const noexcept {
        return TargetRuntime;
    }

    [[nodiscard]] const std::vector<EditorCommand>& ListCommands();
    [[nodiscard]] const EditorCommand* FindCommand(std::string_view Name);

    [[nodiscard]] core::Result<core::Json> Invoke(
        std::string_view Name,
        const core::Json& Params,
        const EditSource& Source
    );

    [[nodiscard]] core::Json Inspect() const;

    // The newest warnings and errors logged after AfterSequence, as log_read gives them.
    [[nodiscard]] core::Json ReadNewProblems(u64 AfterSequence);

    // Runtime::CheckContent and the .playtest.json files, whose steps name commands of this registry.
    [[nodiscard]] runtime::ContentCheck CheckContent();

    [[nodiscard]] bool IsQuitRequested() const noexcept {
        return QuitRequested;
    }
    void RequestQuit() noexcept {
        QuitRequested = true;
    }

    // Who runs the current command; only for a command's handler.
    [[nodiscard]] const EditSource& GetRunningSource() const noexcept {
        return *RunningSource;
    }

    // Runs one frame for a command that waits for the game; Quit when it must end instead.
    [[nodiscard]] core::Result<runtime::FrameEnd> StepFrame();
    // The person ends the running command before its next frame.
    void StopRunningCommand() noexcept {
        StopAsked = true;
    }
    [[nodiscard]] bool IsStopAsked() const noexcept {
        return StopAsked;
    }

    // The files on disk the person's commands wrote since the last call.
    [[nodiscard]] std::set<std::string> TakeFilesWrittenByPerson() noexcept {
        return std::exchange(PersonsFiles, {});
    }
    // While a person works in the Editor, no agent takes unsaved work away.
    void SetPersonPresent(bool Present) noexcept {
        PersonPresent = Present;
    }
    // Only for a command's handler: refuses an agent's command whose Step would lose unsaved work.
    [[nodiscard]] core::Result<void> CheckNoWorkLost(WorkLostBy Step) const;

    // Every edit is a command, so nothing was edited while this stays the same.
    [[nodiscard]] u64 GetCommandsRun() const noexcept {
        return CommandsRun;
    }
    // Ends the step that UndoStack::BeginGroup started; what it changed back to the file's values is saved again.
    void EndUndoGroup(const EditSource& Source);
    [[nodiscard]] UndoStack& GetUndoStack() noexcept {
        return Undo;
    }
    [[nodiscard]] const UndoStack& GetUndoStack() const noexcept {
        return Undo;
    }

    [[nodiscard]] SceneRecorder& GetRecorder() noexcept {
        return *Recorder;
    }
    // Records over the running engine's next frames; GetRecorder tells when it ends. OutputPath as in render_record,
    // which starts here too and waits; the paths of Wanted are filled in.
    [[nodiscard]] core::Result<void> StartRecording(const std::string& OutputPath, SceneRecording Wanted);

    [[nodiscard]] AgentSessionClaim& GetAgentSessionClaim() noexcept {
        return SessionClaim;
    }

    [[nodiscard]] RebuildRestartSwitch& GetRebuildRestartSwitch() noexcept {
        return RebuildRestart;
    }

    [[nodiscard]] UnsavedEditsFile& GetUnsavedEditsFile() noexcept {
        return UnsavedEdits;
    }
    // Called every frame by the Editor.
    void AutosaveUnsavedEdits(UnsavedEditsFile::TimePoint Now) {
        UnsavedEdits.Update(TargetRuntime, CommandsRun, Now);
    }
    // The run ends without asking the person about their edits, so the next Editor offers them.
    void KeepUnsavedEditsForNextRun() {
        UnsavedEdits.LeaveForNextRun(TargetRuntime);
    }

private:
    runtime::Runtime& TargetRuntime;
    const EditSource* RunningSource = nullptr;
    bool StopAsked = false;
    UndoStack Undo;
    UnsavedEditsFile UnsavedEdits;
    u64 CommandsRun = 0;
    u64 CommandsFailed = 0;
    bool QuitRequested = false;
    bool PersonPresent = false;
    std::set<std::string> PersonsFiles;
    RebuildRestartSwitch RebuildRestart;
    AgentSessionClaim SessionClaim;
    std::unique_ptr<SceneRecorder> Recorder;
    std::vector<EditorCommand> CachedCommands;
    std::string CachedTypeNames;
};

}  // namespace plana::agent
