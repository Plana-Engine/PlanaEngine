#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/UnknownName.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::runtime {

core::Result<core::Json> Runtime::PatchTuning(std::string_view Domain, const core::Json& Patch) {
    if (core::Result<void> Patched = Self->WriteLiveTuning(
            {.What = RepeatedChange::Kind::TuningPatch, .Name = std::string(Domain), .Value = Patch}
        );
        !Patched) {
        return core::Fail(std::move(Patched).error());
    }
    return world::InspectTuning(Self->ActiveWorld, Domain);
}

core::Result<void> Runtime::ReplaceTuning(std::string_view Domain, const core::Json& FileJson) {
    return Self->WriteLiveTuning(
        {.What = RepeatedChange::Kind::TuningReplace, .Name = std::string(Domain), .Value = FileJson}
    );
}

// A change made while a rewind replays its ticks starts from the live values, not from those of the past.
core::Result<void> Runtime::Impl::WriteLiveTuning(const RepeatedChange& Change) {
    if (Replay.Phase != ReplayPhase::Rewinding) {
        return WriteTuning(Change);
    }
    core::Json& LiveTuning = Replay.LiveTuning;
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
    LiveTuning[Change.Name] = world::TuningFileJson(ActiveWorld, Change.Name);
    return {};
}

core::Result<void> Runtime::Impl::WriteTuning(const RepeatedChange& Change) {
    if (ActiveWorld.FindTuning(Change.Name) == nullptr) {
        std::vector<std::string_view> Known;
        for (const world::TuningSlot& Slot : ActiveWorld.GetTunings()) {
            Known.push_back(Slot.Name);
        }
        return core::Fail(core::ErrorCode::NotFound, core::DescribeUnknownName("tuning domain", Change.Name, Known));
    }
    if (core::Result<void> Written = Change.What == RepeatedChange::Kind::TuningPatch
            ? ActiveWorld.PatchTuning(Change.Name, Change.Value)
            : world::ReplaceTuningFromFileJson(ActiveWorld, Change.Name, Change.Value);
        !Written) {
        return Written;
    }
    if (Change.What == RepeatedChange::Kind::TuningReplace) {
        RecordRepeatedChange(Change);
        return {};
    }
    RepeatedChange Repeated{.What = Change.What, .Name = Change.Name, .Value = core::Json::MakeObject()};
    for (const auto& [Key, Value] : Change.Value.Members()) {
        if (!ActiveWorld.FindTuning(Change.Name)->IsViewOption(Key)) {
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

core::Result<void> Runtime::Impl::ReloadTuningFile(const world::TuningSlot& Slot, const core::Json& FileJson) {
    const std::string Name(Slot.Name);
    const core::Json Unsaved = world::FindUnsavedTuningFields(ActiveWorld, Slot);
    if (core::Result<void> Replaced = Owner.ReplaceTuning(Name, FileJson); !Replaced) {
        ActiveWorld.NoteTuningFileError(Name, Replaced.error().Message);
        return Replaced;
    }
    ActiveWorld.NoteTuningIsAsInFile(Name);
    if (Unsaved.IsEmpty()) {
        return {};
    }
    PLANA_LOG_INFO("Tuning '{}' keeps its unsaved values over the ones its file now has", Name);
    if (core::Result<core::Json> Kept = Owner.PatchTuning(Name, Unsaved); !Kept) {
        return core::Fail(std::move(Kept).error());
    }
    return {};
}

}  // namespace plana::runtime
