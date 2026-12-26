#include "plana/agent/EditorCommandRegistry.h"

#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorCommandGroups.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/EnumNames.h"
#include "plana/core/UnknownName.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr std::array CommandGroups = {
    &ListWorldCommands,
    &ListEntityCommands,
    &ListAssetCommands,
    &ListSimulationCommands,
    &ListCaptureCommands,
    &ListCaptureCompareCommands,
    &ListDebugCommands,
    &ListEditHistoryCommands,
    &ListSceneCommands,
    &ListTuningCommands,
    &ListEngineCommands,
    &ListMaterialCommands,
    &ListHumanoidCommands,
    &ListParticleCommands,
    &ListReplayCommands,
    &ListPlaytestCommands,
};

[[nodiscard]] std::vector<EditorCommand> BuildCommands(const world::World& SourceWorld) {
    std::vector<EditorCommand> Table;
    for (const auto ListGroup : CommandGroups) {
        std::ranges::move(ListGroup(SourceWorld), std::back_inserter(Table));
    }
    for (EditorCommand& Command : Table) {
        switch (Command.Kind) {
            case EditorCommandKind::Query:
                Command.Description += ". [query: reads only]";
                break;
            case EditorCommandKind::Edit:
                Command.Description += ". [edit: recorded for scene_save]";
                break;
            case EditorCommandKind::Control:
                Command.Description += ". [control: drives the running engine; scene_save never keeps it]";
                break;
        }
    }
    return Table;
}

// "scene_open" shows the scene_ tools, and a name of no such group every tool.
[[nodiscard]] std::string DescribeUnknownTool(std::string_view Name, const std::vector<EditorCommand>& Commands) {
    const std::string_view Group = Name.substr(0, Name.find_first_of("_."));
    std::vector<std::string_view> All;
    std::vector<std::string_view> InGroup;
    for (const EditorCommand& Command : Commands) {
        if (Command.ForEditorOnly) {
            continue;
        }
        All.push_back(Command.Name);
        if (Command.Name.substr(0, Command.Name.find('_')) == Group) {
            InGroup.push_back(Command.Name);
        }
    }
    return core::DescribeUnknownName("tool", Name, InGroup.empty() ? All : InGroup);
}

}  // namespace

core::Json WithPropertySchema(
    const core::TypeDescriptor& Params,
    std::string_view Key,
    const core::Json& PropertySchema
) {
    core::Json Schema = Params.BuildJsonSchema();
    core::Json& Property = Schema["properties"][Key];
    core::Json Described = PropertySchema;
    if (Property.Contains("description")) {
        Described["description"] = Property["description"];
    }
    Property = std::move(Described);
    return Schema;
}

void AddDefaults(core::Json& Schema, const core::Json& Defaults) {
    for (const auto& [Key, Value] : Defaults.Members()) {
        const bool SaysNothing =
            Value.IsNull() || Value == core::Json("") || ((Value.IsArray() || Value.IsObject()) && Value.IsEmpty());
        const bool IsRequired = std::ranges::contains(std::as_const(Schema)["required"].Elements(), core::Json(Key));
        if (!SaysNothing && !IsRequired) {
            Schema["properties"][Key]["default"] = Value;
        }
    }
}

const char* EditorCommandKindToString(EditorCommandKind Kind) noexcept {
    switch (Kind) {
        case EditorCommandKind::Query:
            return "query";
        case EditorCommandKind::Edit:
            return "edit";
        case EditorCommandKind::Control:
            return "control";
    }
    return "control";
}

EditorCommandRegistry::EditorCommandRegistry(runtime::Runtime& InRuntime) noexcept
    : TargetRuntime(InRuntime)
    , Recorder(std::make_unique<SceneRecorder>(InRuntime)) {}

EditorCommandRegistry::~EditorCommandRegistry() = default;

namespace {

// The input schemas list these names, and swapped game code can rename a type without changing how many there are.
[[nodiscard]] std::string JoinTypeNames(const world::World& SourceWorld) {
    std::string Names;
    for (const auto& Types :
         {SourceWorld.GetRegisteredComponents(), SourceWorld.GetRequestTypes(), SourceWorld.GetMessageTypes()}) {
        for (const core::TypeDescriptor* const Type : Types) {
            Names.append(Type->Name).push_back(' ');
        }
        Names.push_back('\n');
    }
    return Names;
}

}  // namespace

core::Result<void> EditorCommandRegistry::CheckNoWorkLost(WorkLostBy Step) const {
    if (!PersonPresent || GetRunningSource().GetKind() != EditSource::Kind::Agent) {
        return {};
    }
    UnsavedWork Work = FindUnsavedWork(TargetRuntime, Step);
    if (Step != WorkLostBy::Quitting) {
        Work.ParticleEffects.clear();  // they stay open
    }
    if (Work.IsEmpty()) {
        return {};
    }
    return core::Fail(
        core::ErrorCode::Refused,
        std::format(
            "nothing changed, because this would lose unsaved work of the person or of you: {}. Take back what you "
            "changed yourself (edit_undo, scene_discard); ask the person to save the rest or to do this step "
            "themselves",
            Work.Describe()
        )
    );
}

const std::vector<EditorCommand>& EditorCommandRegistry::ListCommands() {
    const world::World& SourceWorld = TargetRuntime.GetWorld();
    std::string TypeNames = JoinTypeNames(SourceWorld);
    if (CachedCommands.empty() || CachedTypeNames != TypeNames) {
        CachedCommands = BuildCommands(SourceWorld);
        CachedTypeNames = std::move(TypeNames);
    }
    return CachedCommands;
}

const EditorCommand* EditorCommandRegistry::FindCommand(std::string_view Name) {
    const std::vector<EditorCommand>& Commands = ListCommands();
    const auto It = std::ranges::find(Commands, Name, &EditorCommand::Name);
    return It == Commands.end() ? nullptr : &*It;
}

core::Result<core::Json> EditorCommandRegistry::Invoke(
    std::string_view Name,
    const core::Json& Params,
    const EditSource& Source
) {
    if (!Params.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{} params must be a JSON object", Name));
    }
    const EditorCommand* Command = FindCommand(Name);
    if (Command == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, DescribeUnknownTool(Name, ListCommands()));
    }
    const EditSource* const OuterSource = std::exchange(RunningSource, &Source);
    if (OuterSource == nullptr) {
        StopAsked = false;
    }
    const bool OwnGroup = !Undo.HasOpenGroup(Source);
    if (OwnGroup) {
        Undo.BeginGroup(Source);
    }
    const platform::VirtualFileSystem& Vfs = TargetRuntime.GetVfs();
    const u64 WritesBefore = Vfs.GetWriteCount();
    core::Result<core::Json> Result = Command->Run(*this, Params);
    if (Source.GetKind() == EditSource::Kind::Human) {
        for (std::string& File : Vfs.ListFilesWrittenSince(WritesBefore)) {
            PersonsFiles.insert(std::move(File));
        }
    }
    if (OwnGroup) {
        EndUndoGroup(Source);
    }
    RunningSource = OuterSource;
    ++CommandsRun;
    CommandsFailed += Result ? 0u : 1u;
    return Result;
}

void EditorCommandRegistry::EndUndoGroup(const EditSource& Source) {
    if (const UndoStep* const Step = Undo.TryGetOpenStep(Source); Step != nullptr) {
        Step->ForgetUnchanged(TargetRuntime);
    }
    Undo.EndGroup(Source);
}

core::Result<runtime::FrameEnd> EditorCommandRegistry::StepFrame() {
    return StopAsked ? runtime::FrameEnd::Quit : TargetRuntime.StepFrame();
}

core::Json EditorCommandRegistry::Inspect() const {
    Recorder->UpdateEncoding();
    return core::Json{
        {"subsystem", "plana::agent::EditorCommandRegistry"},
        {"commands_run", CommandsRun},
        {"commands_failed", CommandsFailed},
        {"quit_requested", QuitRequested},
        {"recording",
         {{"phase", core::EnumName(Recorder->GetPhase())},
          {"progress", Recorder->GetProgress()},
          {"last",
           Recorder->GetResult() ? *Recorder->GetResult() : core::Json(Recorder->GetResult().error().Message)}}},
    };
}

}  // namespace plana::agent
