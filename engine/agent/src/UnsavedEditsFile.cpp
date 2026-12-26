#include "plana/agent/UnsavedEditsFile.h"

#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "plana/agent/UnsavedWork.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

// "unsaved_edits_engine.json" -> "unsaved_edits_engine.put_off_1.json"
constexpr const char* PutOffMark = ".put_off_";

[[nodiscard]] core::Result<std::string> ReadText(const std::filesystem::path& File) {
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(File);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    return std::string(Bytes->begin(), Bytes->end());
}

[[nodiscard]] core::Result<UnsavedEditsFile::Leftover> ParseLeftover(std::string_view Text) {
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

[[nodiscard]] core::Json Describe(const runtime::Runtime& SourceRuntime, const UnsavedWork& Work) {
    core::Json Tunings = core::Json::MakeObject();
    for (const std::string& Name : Work.Tunings) {
        Tunings[Name] = world::TuningFileJson(SourceRuntime.GetWorld(), Name);
    }
    const bool SceneChanged = !Work.Scenes.empty();
    return core::Json{
        {"scene_path", SceneChanged ? Work.Scenes.front().Path : SourceRuntime.GetLoadedScenePath()},
        {"scene_edits", SceneChanged ? Work.Scenes.front().Edits.ToJson() : world::SceneEditSet{}.ToJson()},
        {"tunings", std::move(Tunings)},
        {"materials", runtime::CaptureUnsavedMaterials(SourceRuntime)},
        {"particle_effects", SourceRuntime.GetParticleEffectEdits().DescribeUnsaved()},
    };
}

}  // namespace

usize UnsavedEditsFile::Leftover::CountEntities() const {
    const core::Json* const Entities = SceneEdits.Find("entities");
    return Entities != nullptr ? Entities->Size() : 0u;
}

core::Result<UnsavedEditsFile::Leftover> UnsavedEditsFile::Read(const std::filesystem::path& File) {
    const core::Result<std::string> Text = ReadText(File);
    if (!Text) {
        return core::Fail(Text.error());
    }
    core::Result<Leftover> Parsed = ParseLeftover(*Text);
    if (Parsed) {
        Parsed->File = File;
    }
    return Parsed;
}

std::vector<std::filesystem::path> UnsavedEditsFile::ListKept(const std::filesystem::path& InFile) {
    std::vector<std::filesystem::path> Files;
    std::error_code Error;
    if (std::filesystem::exists(InFile, Error)) {
        Files.push_back(InFile);
    }
    const std::string PutOffStart = platform::PathToUtf8(InFile.stem()) + PutOffMark;
    for (const auto& Entry : std::filesystem::directory_iterator(InFile.parent_path(), Error)) {
        if (platform::PathToUtf8(Entry.path().filename()).starts_with(PutOffStart)) {
            Files.push_back(Entry.path());
        }
    }
    std::ranges::sort(Files);
    return Files;
}

void UnsavedEditsFile::Open(std::filesystem::path InFile) {
    *this = {};
    File = std::move(InFile);
    Others = ListKept(File);
    OfferNext();
}

void UnsavedEditsFile::OfferAlso(
    std::vector<std::filesystem::path> Files,
    std::vector<platform::ExclusiveFileLock> Marks
) {
    std::ranges::move(Files, std::back_inserter(Others));
    std::ranges::move(Marks, std::back_inserter(OtherMarks));
    if (!Found.has_value()) {
        OfferNext();
    }
}

void UnsavedEditsFile::OfferNext() {
    Found.reset();
    while (!Others.empty() && !Found.has_value()) {
        const std::filesystem::path Next = std::move(Others.front());
        Others.erase(Others.begin());
        if (core::Result<Leftover> Kept = Read(Next); Kept) {
            Found = *std::move(Kept);
        } else {
            // Under another name, so this run does not write over what a person may still repair.
            std::filesystem::path Aside = Next;
            Aside += ".unreadable";
            std::error_code Error;
            std::filesystem::rename(Next, Aside, Error);
            Unreadable = platform::PathToUtf8(Error ? Next : Aside);
            PLANA_LOG_WARN("The last run's unsaved edits in '{}' cannot be read: {}", Unreadable, Kept.error().Message);
        }
    }
    if (!Found.has_value()) {
        OtherMarks.clear();
    }
}

void UnsavedEditsFile::Close() {
    if (!File.empty() && !Found.has_value()) {
        std::error_code Error;
        std::filesystem::remove(File, Error);
    }
    *this = {};
}

void UnsavedEditsFile::Update(const runtime::Runtime& SourceRuntime, u64 CommandsRun, TimePoint Now) {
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
    NextWrite = Now + WriteInterval;
    const core::Result<void> Done = WriteUnsaved(SourceRuntime);
    Changed = !Done;
    std::string Problem = Done ? std::string() : Done.error().Message;
    if (!Problem.empty() && Problem != WriteProblem) {
        PLANA_LOG_WARN("A crash would lose the unsaved edits: {}", Problem);
    }
    WriteProblem = std::move(Problem);
}

void UnsavedEditsFile::LeaveForNextRun(const runtime::Runtime& SourceRuntime) {
    if (!File.empty() && !Found.has_value()) {
        if (const core::Result<void> Done = WriteUnsaved(SourceRuntime); !Done) {
            PLANA_LOG_ERROR("The unsaved edits are lost: {}", Done.error().Message);
        }
    }
    *this = {};
}

core::Result<void> UnsavedEditsFile::WriteUnsaved(const runtime::Runtime& SourceRuntime) {
    const UnsavedWork Work = FindUnsavedWork(SourceRuntime, WorkLostBy::Quitting);
    const std::string Text = Work.IsEmpty() ? std::string() : core::ToCanonicalJsonText(Describe(SourceRuntime, Work));
    return Text == Written ? core::Result<void>{} : Write(Text);
}

core::Result<void> UnsavedEditsFile::Write(const std::string& Text) {
    if (Text.empty()) {
        std::error_code Error;
        std::filesystem::remove(File, Error);
        if (Error) {
            return core::Fail(
                core::ErrorCode::IoFailed,
                std::format("cannot delete '{}': {}", platform::PathToUtf8(File), Error.message())
            );
        }
    } else if (
        core::Result<void> Done = platform::WriteFileAtomic(File, std::vector<u8>(Text.begin(), Text.end())); !Done
    ) {
        return Done;
    }
    Written = Text;
    return {};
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
            TargetRuntime.OpenSceneForEditing(Found->ScenePath, *std::move(Edits));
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
            TuningNames.PushBack(Name);
        } else {
            Problems.PushBack(Replaced.error().Message);
        }
    }
    for (std::string& Problem : runtime::RestoreMaterialOverrides(TargetRuntime, Found->Materials)) {
        Problems.PushBack(std::move(Problem));
    }
    for (std::string& Problem : TargetRuntime.GetParticleEffectEdits().RestoreUnsaved(Found->ParticleEffects)) {
        Problems.PushBack(std::move(Problem));
    }
    core::Json Result{
        {"scene_path", Found->ScenePath},
        {"edited_entities", TargetRuntime.GetSceneEdits().GetEntityCount()},
        {"skipped_edit_entities", std::move(SkippedJson)},
        {"tunings", std::move(TuningNames)},
        {"materials", runtime::CaptureMaterialOverrides(TargetRuntime).Size()},
        {"particle_effects", TargetRuntime.GetParticleEffectEdits().ListUnsaved()},
        {"problems", std::move(Problems)},
        {"others_waiting", Others.size()},
    };
    // From here on these are this run's own unsaved edits.
    std::error_code Error;
    std::filesystem::rename(Found->File, File, Error);
    if (Error) {
        PLANA_LOG_WARN(
            "'{}' stays although its edits are back: {}",
            platform::PathToUtf8(Found->File),
            Error.message()
        );
    }
    Written = ReadText(File).value_or(std::string());
    Others.clear();
    OfferNext();
    return Result;
}

void UnsavedEditsFile::DiscardLeftover() {
    if (Found.has_value()) {
        std::error_code Error;
        std::filesystem::remove(Found->File, Error);
        if (Error) {
            PLANA_LOG_WARN("The last run's unsaved edits will be offered again: {}", Error.message());
        }
        OfferNext();
    }
}

void UnsavedEditsFile::PutOffLeftover() {
    if (Found.has_value() && Found->File == File) {
        std::filesystem::path PutOff;
        std::error_code Error;
        for (u32 Number = 1; PutOff.empty() || std::filesystem::exists(PutOff, Error); ++Number) {
            PutOff = File;
            PutOff.replace_filename(platform::PathToUtf8(File.stem()) + std::format("{}{}.json", PutOffMark, Number));
        }
        std::filesystem::rename(File, PutOff, Error);
        if (Error) {
            PLANA_LOG_WARN("The unsaved edits cannot be put off: {}", Error.message());
            return;
        }
    }
    OfferNext();
}

}  // namespace plana::agent
