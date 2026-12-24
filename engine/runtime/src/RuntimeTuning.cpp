#include <format>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningFile.h"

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
    RecordRepeatedChange(Change);
    return {};
}

}  // namespace plana::runtime
