// The one way the world's tuning resources change while the engine runs.

#include <format>

#include "RuntimeImpl.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningFile.h"

namespace plana::runtime {

core::Result<core::Json> Runtime::PatchTuning(std::string_view Domain, const core::Json& Patch) {
    if (Self->ActiveWorld.FindTuning(Domain) == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("Unknown tuning domain '{}'", Domain));
    }
    if (core::Result<void> Patched = Self->ActiveWorld.PatchTuning(Domain, Patch); !Patched) {
        return core::Fail(std::move(Patched).error());
    }
    RecordRepeatedChange(core::Json{{"domain", Domain}, {"patch", Patch}});
    return world::InspectTuning(Self->ActiveWorld, Domain);
}

core::Result<void> Runtime::ReplaceTuning(std::string_view Domain, const core::Json& FileJson) {
    if (Self->ActiveWorld.FindTuning(Domain) == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("tuning '{}' cannot be replaced here", Domain));
    }
    if (core::Result<void> Replaced = world::ReplaceTuningFromFileJson(Self->ActiveWorld, Domain, FileJson);
        !Replaced) {
        return Replaced;
    }
    RecordRepeatedChange(core::Json{{"domain", Domain}, {"replace", FileJson}});
    return {};
}

}  // namespace plana::runtime
