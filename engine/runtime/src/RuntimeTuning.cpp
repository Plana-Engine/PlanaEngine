#include <format>
#include <string>
#include <utility>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::runtime {

core::Result<core::Json> Runtime::PatchTuning(std::string_view Domain, const core::Json& Patch) {
    if (core::Result<void> Patched =
            WriteLiveTuning({.What = RepeatedChange::Kind::TuningPatch, .Name = std::string(Domain), .Value = Patch});
        !Patched) {
        return core::Fail(std::move(Patched).error());
    }
    return world::InspectTuning(Self->ActiveWorld, Domain);
}

core::Result<void> Runtime::ReplaceTuning(std::string_view Domain, const core::Json& FileJson) {
    return WriteLiveTuning(
        {.What = RepeatedChange::Kind::TuningReplace, .Name = std::string(Domain), .Value = FileJson}
    );
}

// A change made while a rewind replays its ticks starts from the live values, not from those of the past.
core::Result<void> Runtime::WriteLiveTuning(const RepeatedChange& Change) {
    if (Self->Replay.Phase != ReplayPhase::Rewinding) {
        return WriteTuning(Change);
    }
    core::Json& LiveTuning = Self->Replay.LiveTuning;
    if (const core::Json* const Live = LiveTuning.Find(Change.Name); Live != nullptr) {
        if (core::Result<void> Replaced =
                WriteTuning({.What = RepeatedChange::Kind::TuningReplace, .Name = Change.Name, .Value = *Live});
            !Replaced) {
            return Replaced;
        }
    }
    if (core::Result<void> Written = WriteTuning(Change); !Written) {
        return Written;
    }
    LiveTuning[Change.Name] = world::TuningFileJson(Self->ActiveWorld, Change.Name);
    return {};
}

core::Result<void> Runtime::WriteTuning(const RepeatedChange& Change) {
    if (Self->ActiveWorld.FindTuning(Change.Name) == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Unknown tuning domain '{}'", Change.Name));
    }
    if (core::Result<void> Written = Change.What == RepeatedChange::Kind::TuningPatch
            ? Self->ActiveWorld.PatchTuning(Change.Name, Change.Value)
            : world::ReplaceTuningFromFileJson(Self->ActiveWorld, Change.Name, Change.Value);
        !Written) {
        return Written;
    }
    if (Change.What == RepeatedChange::Kind::TuningReplace) {
        RecordRepeatedChange(Change);
        return {};
    }
    RepeatedChange Repeated{.What = Change.What, .Name = Change.Name, .Value = core::Json::MakeObject()};
    for (const auto& [Key, Value] : Change.Value.Members()) {
        if (!Self->ActiveWorld.FindTuning(Change.Name)->IsViewOption(Key)) {
            Repeated.Value[Key] = Value;
        }
    }
    const bool ChangesOnlyTheView = Repeated.Value.IsEmpty() && !Change.Value.IsEmpty();
    if (!ChangesOnlyTheView) {
        RecordRepeatedChange(std::move(Repeated));
    }
    return {};
}

core::Result<std::string> Runtime::SaveTuning(std::string_view Domain) {
    const world::TuningSlot* const Slot = Self->ActiveWorld.FindTuning(Domain);
    if (Slot == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no tuning domain '{}'", Domain));
    }
    std::string Path = world::TuningFilePath(*Slot);
    if (core::Result<void> Saved = world::SaveTuningFile(Self->ActiveWorld, Slot->Name, Self->Vfs, Path); !Saved) {
        return core::Fail(std::move(Saved).error());
    }
    // The file is not a change from outside.
    if (Self->Config.EnableHotReload) {
        WatchForHotReload(Self->Watcher, Path, Self->Vfs.LooseFilePath(Path));
    }
    return Path;
}

core::Result<void> Runtime::ReloadTuningFile(const world::TuningSlot& Slot, const core::Json& FileJson) {
    const std::string Name(Slot.Name);
    const core::Json Unsaved = world::FindUnsavedTuningFields(Self->ActiveWorld, Slot);
    if (core::Result<void> Replaced = ReplaceTuning(Name, FileJson); !Replaced) {
        Self->ActiveWorld.NoteTuningFileError(Name, Replaced.error().Message);
        return Replaced;
    }
    Self->ActiveWorld.NoteTuningIsAsInFile(Name);
    if (Unsaved.IsEmpty()) {
        return {};
    }
    PLANA_LOG_INFO("Tuning '{}' keeps its unsaved values over the ones its file now has", Name);
    if (core::Result<core::Json> Kept = PatchTuning(Name, Unsaved); !Kept) {
        return core::Fail(std::move(Kept).error());
    }
    return {};
}

}  // namespace plana::runtime
