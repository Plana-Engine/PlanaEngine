#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorCommandGroups.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

[[nodiscard]] core::Json DescribeUndo(const UndoResult& Result) {
    core::Json Problems = core::Json::MakeArray();
    for (const std::string& Problem : Result.Problems) {
        Problems.PushBack(Problem);
    }
    return core::Json{{"summary", Result.Describe()}, {"problems", std::move(Problems)}};
}

core::Result<void> CheckMayTakeBack(
    const EditorCommandRegistry& Commands,
    const UndoStep* Next,
    std::string_view Action
) {
    const EditSource& Source = Commands.GetRunningSource();
    if (Next == nullptr) {
        return core::Fail(core::ErrorCode::Refused, std::format("there is nothing to {}", Action));
    }
    if (Source.GetKind() == EditSource::Kind::Agent && Next->GetSource() != Source) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("the next edit to {} is not yours; only the person can {} it (Ctrl+Z / Ctrl+Y)", Action, Action)
        );
    }
    if (Commands.GetUndoStack().IsStillRecordedByOther(*Next, Source)) {
        return core::Fail(
            core::ErrorCode::Refused,
            std::format("the newest edit is part of an AI answer that goes on; {} it once the answer is done", Action)
        );
    }
    return {};
}

struct EditUndoParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditUndoParams>().Build();
        return Descriptor;
    }
};

struct EditRedoParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditRedoParams>().Build();
        return Descriptor;
    }
};

struct EditHistoryParams {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<EditHistoryParams>("EditHistoryParams").Build();
        return Descriptor;
    }
};

struct EditRevertParams {
    u32 Step = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<EditRevertParams>("EditRevertParams")
                                                           .Field("Step", &EditRevertParams::Step)
                                                           .Describe("The step's number from edit_history")
                                                           .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleEditUndo(EditorCommandRegistry& Commands, const EditUndoParams&) {
    if (core::Result<void> Allowed = CheckMayTakeBack(Commands, Commands.GetUndoStack().TryGetNextUndo(), "undo");
        !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    return DescribeUndo(Commands.GetUndoStack().Undo(Commands.GetRuntime()));
}

core::Result<core::Json> HandleEditRedo(EditorCommandRegistry& Commands, const EditRedoParams&) {
    if (core::Result<void> Allowed = CheckMayTakeBack(Commands, Commands.GetUndoStack().TryGetNextRedo(), "redo");
        !Allowed) {
        return core::Fail(std::move(Allowed).error());
    }
    return DescribeUndo(Commands.GetUndoStack().Redo(Commands.GetRuntime()));
}

core::Result<core::Json> HandleEditHistory(EditorCommandRegistry& Commands, const EditHistoryParams&) {
    const std::vector<UndoStep>& Steps = Commands.GetUndoStack().GetSteps();
    core::Json Listed = core::Json::MakeArray();
    for (usize Index = Steps.size(); Index-- > 0u;) {
        const UndoStep& Step = Steps[Index];
        const bool ByAgent = Step.GetSource().GetKind() == EditSource::Kind::Agent;
        core::Json Changes = core::Json::MakeArray();
        for (const UndoChange& Change : Step.ListChanges(Commands.GetRuntime())) {
            Changes.PushBack(
                core::Json{
                    {"target", Change.Target},
                    {"what", Change.What},
                    {"before", Change.Before},
                    {"now", Change.Now}
                }
            );
        }
        core::Json Entry{{"step", Index}, {"by", ByAgent ? "agent" : "person"}, {"changes", std::move(Changes)}};
        if (ByAgent) {
            Entry["session"] = Step.GetSource().GetSessionId();
        }
        Listed.PushBack(std::move(Entry));
    }
    return core::Json{{"steps", std::move(Listed)}, {"redo_count", Commands.GetUndoStack().GetUndone().size()}};
}

core::Result<core::Json> HandleEditRevert(EditorCommandRegistry& Commands, const EditRevertParams& Params) {
    UndoStack& Undo = Commands.GetUndoStack();
    const std::vector<UndoStep>& Steps = Undo.GetSteps();
    if (Params.Step >= Steps.size()) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("there is no step {}; edit_history lists {} steps (0 is the oldest)", Params.Step, Steps.size())
        );
    }
    if (Commands.GetRunningSource().GetKind() == EditSource::Kind::Agent &&
        Steps[Params.Step].GetSource() != Commands.GetRunningSource()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "that step is not yours; only the person can revert it (Undo History in the Editor)"
        );
    }
    return DescribeUndo(Undo.Revert(Params.Step, Commands.GetRuntime(), Commands.GetRunningSource()));
}

}  // namespace

std::vector<EditorCommand> ListEditHistoryCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleEditUndo>(
            "edit_undo",
            "Take back your newest edit: entities, tuning, material looks and prefab files go back to "
            "before it (simulation progress stays). The person and agents share one history, newest "
            "first, and you can undo only while your edit is the newest. Inside one AI chat reply all "
            "its edits are one step"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleEditRedo>(
            "edit_redo",
            "Make the edit edit_undo took back again. A new edit drops what could be redone"
        ),
        MakeCommand<EditorCommandKind::Query, &HandleEditHistory>(
            "edit_history",
            "List the undo history of the person and agents, newest first: each step's number, who made "
            "it (person or agent and its session) and what it changed (entity, component.field, value "
            "before the step and now). redo_count says how many undone steps edit_redo can bring back"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleEditRevert>(
            "edit_revert",
            "Take back one step of edit_history however old, keeping the newer ones: what it changed "
            "goes back to before it (later edits of the same fields too). It is recorded as a new edit, "
            "so edit_undo brings the step back. An agent reverts only its own steps"
        ),
    };
}

}  // namespace plana::agent
