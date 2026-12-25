#include "plana/agent/UnsavedEditsFile.h"

#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "plana/agent/MaterialOverrides.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

[[nodiscard]] core::Result<UnsavedEditsFile::Leftover> ReadLeftover(const std::string& Text) {
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    if (!Root) {
        return core::Fail(Root.error());
    }
    if (!Root->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "not a JSON object");
    }
    UnsavedEditsFile::Leftover Read;
    core::JsonObjectReader Reader(*Root, "unsaved edits");
    Reader.ReadRequired("scene_path", Read.ScenePath);
    Reader.Read("scene_edits", Read.SceneEdits);
    Reader.Read("tunings", Read.Tunings);
    Reader.Read("materials", Read.Materials);
    Reader.Read("particle_effects", Read.ParticleEffects);
    if (core::Result<void> Done = Reader.Finish(); !Done) {
        return core::Fail(std::move(Done).error());
    }
    if (!Read.SceneEdits.IsObject() || !Read.Tunings.IsObject() || !Read.Materials.IsObject() ||
        !Read.ParticleEffects.IsObject()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "scene_edits, tunings, materials and particle_effects must be objects"
        );
    }
    return Read;
}

[[nodiscard]] bool IsSavedTuning(
    const runtime::Runtime& SourceRuntime,
    const world::TuningSlot& Slot,
    const core::Json& FileJson
) {
    const std::string Path = world::TuningConfigPath(Slot);
    if (!SourceRuntime.GetVfs().Exists(Path)) {
        return FileJson["values"].IsEmpty();
    }
    const core::Result<core::Json> InFile = SourceRuntime.GetVfs().ReadJson(Path);
    return InFile && *InFile == FileJson;
}

[[nodiscard]] core::Json DescribeTunings(
    const runtime::Runtime& SourceRuntime,
    const std::set<std::string, std::less<>>& Names
) {
    const world::World& World = SourceRuntime.GetWorld();
    core::Json Tunings = core::Json::MakeObject();
    for (const std::string& Name : Names) {
        const world::TuningSlot* const Slot = World.FindTuning(Name);
        if (Slot == nullptr) {
            continue;
        }
        core::Json FileJson = world::TuningFileJson(World, Name);
        if (!IsSavedTuning(SourceRuntime, *Slot, FileJson)) {
            Tunings[Name] = std::move(FileJson);
        }
    }
    return Tunings;
}

}  // namespace

usize UnsavedEditsFile::Leftover::CountEntities() const {
    const core::Json* const Entities = SceneEdits.Find("entities");
    return Entities != nullptr ? Entities->Size() : 0u;
}

void UnsavedEditsFile::Open(std::filesystem::path InFile) {
    *this = {};
    File = std::move(InFile);
    std::error_code Error;
    if (!std::filesystem::exists(File, Error)) {
        return;
    }
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(File);
    Written = Bytes ? std::string(Bytes->begin(), Bytes->end()) : std::string();
    core::Result<Leftover> Read = Bytes ? ReadLeftover(Written) : core::Fail(Bytes.error());
    if (!Read) {
        PLANA_LOG_WARN(
            "The last run's unsaved edits in '{}' cannot be read: {}",
            platform::PathToUtf8(File),
            Read.error().Message
        );
        return;
    }
    Found = *std::move(Read);
}

void UnsavedEditsFile::Close() {
    if (!File.empty() && !Found.has_value()) {
        std::error_code Error;
        std::filesystem::remove(File, Error);
    }
    *this = {};
}

void UnsavedEditsFile::Update(
    const runtime::Runtime& SourceRuntime,
    const UndoStack& Undo,
    u64 CommandsRun,
    TimePoint Now
) {
    if (File.empty() || Found.has_value()) {
        return;
    }
    const Snapshot Current{
        .SceneGeneration = SourceRuntime.GetSceneGeneration(),
        .FileRevision = SourceRuntime.GetSceneEdits().GetFileRevision(),
        .CommandsRun = CommandsRun,
    };
    Changed = Changed || Seen != Current;
    Seen = Current;
    if (!Changed || Now < NextWrite) {
        return;
    }
    Changed = false;
    NextWrite = Now + WriteInterval;
    WriteEdits(SourceRuntime, Undo);
}

void UnsavedEditsFile::LeaveForNextRun(const runtime::Runtime& SourceRuntime, const UndoStack& Undo) {
    if (!File.empty() && !Found.has_value()) {
        WriteEdits(SourceRuntime, Undo);
    }
    *this = {};
}

void UnsavedEditsFile::WriteEdits(const runtime::Runtime& SourceRuntime, const UndoStack& Undo) {
    for (const UndoStep& Step : Undo.GetSteps()) {
        for (const auto& [Name, Fields] : Step.GetTuningFieldsBefore()) {
            ChangedTunings.insert(Name);
        }
    }
    const core::Json Edits = Describe(SourceRuntime);
    const bool NothingUnsaved = SourceRuntime.GetUnsavedScene().Edits.IsEmpty() && Edits["tunings"].IsEmpty() &&
        Edits["materials"].IsEmpty() && Edits["particle_effects"].IsEmpty();
    const std::string Text = NothingUnsaved ? std::string() : core::ToCanonicalJsonText(Edits);
    if (Text != Written) {
        Write(Text);
    }
}

core::Json UnsavedEditsFile::Describe(const runtime::Runtime& SourceRuntime) const {
    const runtime::UnsavedScene Scene = SourceRuntime.GetUnsavedScene();
    return core::Json{
        {"scene_path", Scene.Path},
        {"scene_edits", Scene.Edits.ToJson()},
        {"tunings", DescribeTunings(SourceRuntime, ChangedTunings)},
        {"materials", CaptureMaterialOverrides(SourceRuntime)},
        {"particle_effects", SourceRuntime.DescribeUnsavedParticleEffects()},
    };
}

void UnsavedEditsFile::Write(const std::string& Text) {
    Written = Text;
    if (Text.empty()) {
        std::error_code Error;
        std::filesystem::remove(File, Error);
        return;
    }
    if (const core::Result<void> Done = platform::WriteFileAtomic(File, std::vector<u8>(Text.begin(), Text.end()));
        !Done) {
        PLANA_LOG_WARN("A crash would lose the unsaved edits: {}", Done.error().Message);
    }
}

core::Result<core::Json> UnsavedEditsFile::RestoreLeftover(runtime::Runtime& TargetRuntime) {
    if (!Found.has_value()) {
        return core::Fail(core::ErrorCode::Refused, "no unsaved edits of a crashed run are waiting");
    }
    core::Result<world::SceneEditSet> Edits = world::SceneEditSet::FromJson(Found->SceneEdits);
    if (!Edits) {
        return core::Fail(std::move(Edits).error());
    }
    core::Json SkippedJson = core::Json::MakeArray();
    if (!Found->ScenePath.empty() || !Edits->IsEmpty()) {
        const core::Result<std::vector<core::Uuid>> Skipped =
            TargetRuntime.LoadSceneWithEdits(Found->ScenePath, *std::move(Edits));
        if (!Skipped) {
            return core::Fail(Skipped.error());
        }
        for (const core::Uuid& Id : *Skipped) {
            SkippedJson.PushBack(Id.ToString());
        }
    }
    core::Json TuningNames = core::Json::MakeArray();
    core::Json Problems = core::Json::MakeArray();
    for (const auto& [Name, FileJson] : std::as_const(Found->Tunings).Members()) {
        if (const core::Result<void> Replaced = TargetRuntime.ReplaceTuning(Name, FileJson); Replaced) {
            ChangedTunings.insert(Name);
            TuningNames.PushBack(Name);
        } else {
            Problems.PushBack(Replaced.error().Message);
        }
    }
    ResetMaterialOverrides(TargetRuntime, {});
    for (const auto& [Path, Look] : std::as_const(Found->Materials).Members()) {
        if (const core::Result<void> Restored = RestoreMaterialLook(TargetRuntime, Path, Look); !Restored) {
            Problems.PushBack(Restored.error().Message);
        }
    }
    for (std::string& Problem : TargetRuntime.RestoreUnsavedParticleEffects(Found->ParticleEffects)) {
        Problems.PushBack(std::move(Problem));
    }
    core::Json Result{
        {"scene_path", Found->ScenePath},
        {"edited_entities", TargetRuntime.GetSceneEdits().GetEntityCount()},
        {"skipped_edit_entities", std::move(SkippedJson)},
        {"tunings", std::move(TuningNames)},
        {"materials", CaptureMaterialOverrides(TargetRuntime).Size()},
        {"particle_effects", TargetRuntime.ListUnsavedParticleEffects()},
        {"problems", std::move(Problems)},
    };
    Found.reset();
    return Result;
}

void UnsavedEditsFile::DiscardLeftover() {
    Found.reset();
    Write({});
}

}  // namespace plana::agent
