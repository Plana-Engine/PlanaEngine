#include "AiChatUndo.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <format>
#include <iterator>
#include <system_error>
#include <utility>

#include "EditorShell.h"
#include "plana/agent/EditSource.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"

namespace plana::editor {

namespace {

// The replies whose file changes are kept.
constexpr usize MaxReplies = 20;
constexpr std::string_view CopiesPrefix = "turn_";

[[nodiscard]] agent::EditSource ChatSource() {
    return agent::EditSource::Agent(std::string(AiChatSessionId));
}

}  // namespace

AiChatUndo::AiChatUndo(
    agent::EditorCommandRegistry& InCommands,
    EditorShell& InShell,
    std::filesystem::path InRepositoryRoot,
    std::filesystem::path InDirectory
)
    : Commands(InCommands)
    , Shell(InShell)
    , RepositoryRoot(std::move(InRepositoryRoot))
    , Directory(std::move(InDirectory)) {}

AiChatUndo::~AiChatUndo() {
    EndWorldEdits();
}

void AiChatUndo::ContinueSaved() {
    core::Result<std::vector<agent::AiChatCodeCheckpoint>> Saved =
        agent::ReadAiChatCodeCheckpoints(platform::PathToUtf8(Directory));
    if (!Saved) {
        PLANA_LOG_WARN("AI chat: the earlier replies cannot be undone: {}", Saved.error().Message);
        return;
    }
    std::optional<agent::AiChatCodeCheckpoint> CutOff;
    for (agent::AiChatCodeCheckpoint& Checkpoint : *Saved) {
        const std::string Name = platform::PathToUtf8(platform::Utf8ToPath(Checkpoint.StorageDirectory).filename());
        if (Name.starts_with(CopiesPrefix)) {
            const u64 Number = std::strtoull(Name.c_str() + CopiesPrefix.size(), nullptr, 10);
            NextCheckpointNumber = std::max(NextCheckpointNumber, Number + 1u);
        }
        if (Checkpoint.Finished) {
            Replies.push_back(Reply{.Code = std::move(Checkpoint)});
        } else {
            CutOff = std::move(Checkpoint);
        }
    }
    if (CutOff.has_value()) {
        OpenGroup = 0;
        StartEnding(OpenCode.emplace(*std::move(CutOff)));
    }
}

void AiChatUndo::Forget() {
    EndWorldEdits();
    Work = {};
    Replies.clear();
    Phase = ReplyPhase::None;
    OpenCode.reset();
    PersonsFiles.clear();
    std::error_code FileError;
    std::filesystem::remove_all(Directory, FileError);
}

void AiChatUndo::EndWorldEdits() {
    Commands.EndUndoGroup(ChatSource());
}

void AiChatUndo::KeepFilesWrittenByPerson() {
    if (!OpenCode.has_value() || PersonsFiles.empty()) {
        return;
    }
    for (const std::string& File : std::exchange(PersonsFiles, {})) {
        if (const core::Result<void> Kept = agent::KeepPersonsFile(*OpenCode, File); !Kept) {
            PLANA_LOG_WARN("AI chat: {}", Kept.error().Message);
        }
    }
    Save();
}

void AiChatUndo::Update() {
    const std::set<std::string> Written = Commands.TakeFilesWrittenByPerson();
    if (Phase != ReplyPhase::None) {
        PersonsFiles.insert(PersonsFiles.end(), Written.begin(), Written.end());
    }
    if (Work.valid()) {
        if (Work.wait_for(std::chrono::seconds(0)) != std::future_status::ready) {
            return;
        }
        core::Result<agent::AiChatCodeCheckpoint> Done = Work.get();
        if (Done) {
            OpenCode = *std::move(Done);
        } else {
            PLANA_LOG_WARN("AI chat: file changes of this reply cannot be undone ({})", Done.error().Message);
            OpenCode.reset();
        }
        KeepFilesWrittenByPerson();
        if (Phase == ReplyPhase::Preparing) {
            Phase = ReplyPhase::Prepared;
            Save();
        } else {
            Phase = ReplyPhase::None;
            AddReply(Reply{.Group = OpenGroup, .Code = std::exchange(OpenCode, std::nullopt)});
        }
    }
    KeepFilesWrittenByPerson();
}

bool AiChatUndo::PrepareReply() {
    if (Phase != ReplyPhase::None) {
        return Phase == ReplyPhase::Prepared;
    }
    if (RepositoryRoot.empty()) {
        Phase = ReplyPhase::Prepared;
        return true;
    }
    Phase = ReplyPhase::Preparing;
    Work = std::async(
        std::launch::async,
        &agent::BeginAiChatCodeCheckpoint,
        platform::PathToUtf8(RepositoryRoot),
        platform::PathToUtf8(Directory / std::format("{}{}", CopiesPrefix, NextCheckpointNumber++))
    );
    return false;
}

void AiChatUndo::DropPreparedReply() {
    if (Phase != ReplyPhase::Prepared) {
        return;
    }
    Phase = ReplyPhase::None;
    if (OpenCode.has_value()) {
        DeleteCopies(*OpenCode);
        OpenCode.reset();
        Save();
    }
}

void AiChatUndo::BeginReply() {
    Phase = ReplyPhase::Open;
    OpenGroup = Commands.GetUndoStack().BeginGroup(ChatSource());
}

void AiChatUndo::EndReply() {
    EndWorldEdits();
    if (OpenCode.has_value()) {
        StartEnding(*OpenCode);
        return;
    }
    Phase = ReplyPhase::None;
    AddReply(Reply{.Group = OpenGroup});
}

void AiChatUndo::StartEnding(const agent::AiChatCodeCheckpoint& Code) {
    Phase = ReplyPhase::Ending;
    Work = std::async(std::launch::async, [Checkpoint = Code]() mutable -> core::Result<agent::AiChatCodeCheckpoint> {
        if (core::Result<void> Finished = agent::FinishAiChatCodeCheckpoint(Checkpoint); !Finished) {
            return core::Fail(std::move(Finished).error());
        }
        return std::move(Checkpoint);
    });
}

void AiChatUndo::AddReply(Reply Ended) {
    if (Ended.Code.has_value() && Ended.Code->Changed.empty() && !Ended.Code->HeadMoved) {
        DeleteCopies(*Ended.Code);
        Ended.Code.reset();
    }
    LastReplyChangedNothing = !HasWorldEdits(Ended) && !Ended.Code.has_value();
    if (!LastReplyChangedNothing) {
        Replies.push_back(std::move(Ended));
    }
    if (Replies.size() > MaxReplies) {
        if (const Reply& Oldest = Replies.front(); Oldest.Code.has_value()) {
            DeleteCopies(*Oldest.Code);
        }
        Replies.erase(Replies.begin());
    }
    Save();
}

void AiChatUndo::DeleteCopies(const agent::AiChatCodeCheckpoint& Checkpoint) const {
    std::error_code FileError;
    std::filesystem::remove_all(platform::Utf8ToPath(Checkpoint.StorageDirectory), FileError);
}

void AiChatUndo::Save() {
    if (RepositoryRoot.empty()) {
        return;
    }
    std::vector<agent::AiChatCodeCheckpoint> Checkpoints;
    for (const Reply& Ended : Replies) {
        if (Ended.Code.has_value()) {
            Checkpoints.push_back(*Ended.Code);
        }
    }
    if (OpenCode.has_value()) {
        Checkpoints.push_back(*OpenCode);
    }
    if (const core::Result<void> Written =
            agent::WriteAiChatCodeCheckpoints(platform::PathToUtf8(Directory), Checkpoints);
        !Written) {
        PLANA_LOG_WARN("AI chat: {}", Written.error().Message);
    }
}

bool AiChatUndo::HasWorldEdits(const Reply& Of) const {
    return !Of.WorldReverted && Commands.GetUndoStack().HasStepOf(Of.Group);
}

const AiChatUndo::Reply* AiChatUndo::TryGetNext() const {
    const auto Found = std::ranges::find_if(Replies.rbegin(), Replies.rend(), [this](const Reply& Of) {
        return HasWorldEdits(Of) || Of.Code.has_value();
    });
    return Found != Replies.rend() ? &*Found : nullptr;
}

bool AiChatUndo::IsUnderNewerEdit(const Reply& Of) const {
    return HasWorldEdits(Of) && Commands.GetUndoStack().HasLaterEditOver(Of.Group);
}

bool AiChatUndo::CanUndo() const {
    const Reply* const Next = TryGetNext();
    return Next != nullptr && !IsWorking() && !IsUnderNewerEdit(*Next);
}

std::vector<std::string> AiChatUndo::ListFiles() const {
    const Reply* const Next = TryGetNext();
    std::vector<std::string> Files;
    if (Next == nullptr || !Next->Code.has_value() || Next->Code->HeadMoved || !CanUndo()) {
        return Files;
    }
    for (const agent::AiChatChangedFile& File : Next->Code->Changed) {
        Files.push_back(
            File.Origin == agent::AiChatFileBefore::DidNotExist
                ? Shell.Translate("editor.dialog.undo_reply_deletes", {{"path", File.Path}})
                : File.Path
        );
    }
    return Files;
}

std::string AiChatUndo::Describe() const {
    const Reply* const Next = TryGetNext();
    if (Next == nullptr) {
        return Shell.Translate("editor.chat.undo_nothing");
    }
    if (IsUnderNewerEdit(*Next)) {
        return Shell.Translate("editor.chat.undo_newer_edits");
    }
    u32 Entities = 0;
    u32 TuningDomains = 0;
    bool Materials = false;
    u32 ParticleEffects = 0;
    for (const agent::UndoStep& Step : Commands.GetUndoStack().GetSteps()) {
        if (Step.GetGroup() == Next->Group) {
            const agent::UndoSummary Summary = Step.Summarize(Commands.GetRuntime());
            Entities += Summary.EntityCount;
            TuningDomains += Summary.TuningDomainCount;
            Materials = Materials || Summary.ChangedMaterials;
            ParticleEffects += Summary.ParticleEffectCount;
        }
    }
    std::vector<std::string> Parts;
    if (Entities > 0u) {
        Parts.push_back(Shell.Translate("editor.chat.undo_entities", {{"count", Entities}}));
    }
    if (TuningDomains > 0u) {
        Parts.push_back(Shell.Translate("editor.chat.undo_tuning", {{"count", TuningDomains}}));
    }
    if (Materials) {
        Parts.push_back(Shell.Translate("editor.chat.undo_materials"));
    }
    if (ParticleEffects > 0u) {
        Parts.push_back(Shell.Translate("editor.chat.undo_effects", {{"count", ParticleEffects}}));
    }
    const bool TakesFiles = Next->Code.has_value();
    if (TakesFiles) {
        Parts.push_back(
            Next->Code->HeadMoved ? Shell.Translate("editor.chat.undo_files_committed")
                                  : Shell.Translate("editor.chat.undo_files", {{"count", Next->Code->Changed.size()}})
        );
    }
    std::string Text = Shell.Translate(LastReplyChangedNothing ? "editor.chat.undo_earlier" : "editor.chat.undo_last");
    for (std::size_t Index = 0; Index < Parts.size(); ++Index) {
        Text += (Index == 0u ? " " : ", ") + Parts[Index];
    }
    if (TakesFiles) {
        Text += "\n" + Shell.Translate("editor.chat.undo_not_local");
    }
    return Text;
}

void AiChatUndo::TakeBackWorldEdits(Reply& Of, std::vector<std::string>& Done, std::vector<std::string>& Problems) {
    const std::vector<agent::UndoStep>& Steps = Commands.GetUndoStack().GetSteps();
    const auto Run = [&](std::string_view Command, const core::Json& Params) {
        const core::Result<core::Json> Step = Commands.Invoke(Command, Params, agent::EditSource::Person());
        if (!Step) {
            Problems.push_back(Step.error().Message);
            return false;
        }
        Done.push_back(Step->StringOr("summary"));
        for (const core::Json& Problem : (*Step)["problems"].Elements()) {
            Problems.push_back(*Problem.AsString());
        }
        return true;
    };
    while (!Steps.empty() && Steps.back().GetGroup() == Of.Group) {
        const usize Listed = Steps.size();
        // It stays while the game is in another scene.
        if (!Run("edit_undo", core::Json::MakeObject()) || Steps.size() == Listed) {
            return;
        }
    }
    // A revert is recorded as a step of its own, which drops the oldest one once the history is full.
    for (usize Index = Steps.size(); Index-- > 0u;) {
        const usize Listed = Steps.size();
        if (Steps[Index].GetGroup() != Of.Group) {
            continue;
        }
        if (!Run("edit_revert", {{"step", Index}})) {
            return;
        }
        Of.WorldReverted = true;
        if (Steps.size() == Listed && Index > 0u) {
            --Index;
        }
    }
}

UndoneAiChatReply AiChatUndo::Undo() {
    UndoneAiChatReply Undone;
    const auto Found = std::ranges::find_if(Replies.rbegin(), Replies.rend(), [this](const Reply& Of) {
        return &Of == TryGetNext();
    });
    if (Found == Replies.rend()) {
        return Undone;
    }
    Reply& Next = *Found;
    std::vector<std::string> Done;
    TakeBackWorldEdits(Next, Done, Undone.Problems);
    if (Next.Code.has_value()) {
        const agent::AiChatCodeUndoResult Files = agent::UndoAiChatCodeCheckpoint(*Next.Code);
        for (const std::string& Path : Files.Restored) {
            Done.push_back(Shell.Translate("editor.chat.file_restored", {{"path", Path}}));
        }
        for (const std::string& Path : Files.Skipped) {
            Undone.Problems.push_back(Shell.Translate("editor.chat.file_changed_again", {{"path", Path}}));
        }
        std::ranges::copy(Files.Problems, std::back_inserter(Undone.Problems));
        Undone.NeedsRebuild = Files.NeedsRebuild;
        DeleteCopies(*Next.Code);
        Next.Code.reset();
        Save();
    }
    Undone.Summary = Done.empty() ? Shell.Translate("editor.chat.nothing_undone") : Done.front();
    for (usize Index = 1; Index < Done.size(); ++Index) {
        Undone.Summary += "; " + Done[Index];
    }
    return Undone;
}

}  // namespace plana::editor
