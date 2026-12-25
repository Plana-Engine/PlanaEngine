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
        return core::Fail(core::ErrorCode::NotFound, std::format("Unknown tuning domain '{}'", Change.Name));
    }
    if (core::Result<void> Written = Change.What == RepeatedChange::Kind::TuningPatch
            ? ActiveWorld.PatchTuning(Change.Name, Change.Value)
            : world::ReplaceTuningFromFileJson(ActiveWorld, Change.Name, Change.Value);
        !Written) {
        return Written;
    }
    RecordRepeatedChange(Change);
    return {};
}

core::Result<void> Runtime::Impl::ReloadTuningFile(const world::TuningSlot& Slot, const core::Json& FileJson) {
    const std::string Name(Slot.Name);
    const core::Json Unsaved = world::FindUnsavedTuningFields(ActiveWorld, Slot);
    if (core::Result<void> Replaced = Owner.ReplaceTuning(Name, FileJson); !Replaced) {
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
