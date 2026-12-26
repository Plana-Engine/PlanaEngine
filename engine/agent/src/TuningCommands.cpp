#include <format>
#include <string>
#include <utility>
#include <vector>

#include "EditorCommandGroups.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

struct TuningPatchParams {
    std::string Domain;
    core::Json Patch;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<TuningPatchParams>()
                .Field("Domain", &TuningPatchParams::Domain)
                .Required()
                .Describe("Tuning domain, e.g. render (tone mapper, anti-aliasing, visualization mode)")
                .Field("Patch", &TuningPatchParams::Patch)
                .Required()
                .Describe(R"(Fields to change, e.g. {"tone_mapper": "Aces"})")
                .Build();
        return Descriptor;
    }
};

struct TuningSaveParams {
    std::string Domain;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<TuningSaveParams>()
                                                           .Field("Domain", &TuningSaveParams::Domain)
                                                           .Required()
                                                           .Describe("Tuning domain, as in tuning_patch")
                                                           .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleTuningPatch(WorldEditor& Editor, const TuningPatchParams& Params) {
    return Editor.PatchTuning(Params.Domain, Params.Patch);
}

core::Result<core::Json> HandleTuningSave(EditorCommandRegistry& Commands, const TuningSaveParams& Params) {
    core::Result<std::string> Path = Commands.GetRuntime().SaveTuning(Params.Domain);
    if (!Path) {
        return core::Fail(std::move(Path).error());
    }
    return core::Json{{"domain", Params.Domain}, {"path", *std::move(Path)}};
}

}  // namespace

std::vector<EditorCommand> ListTuningCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Control, &HandleTuningPatch>(
            "tuning_patch",
            "Patch fields of a registered engine or game tuning domain without restart: patch holds "
            "fields only (world_query include_resources shows them). Live only: "
            "tuning_save writes the domain to its tuning file to keep a change"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleTuningSave>(
            "tuning_save",
            "Write a tuning domain's live values to its tuning file, which keeps what tuning_patch changed. "
            "Save only when the user asks"
        ),
    };
}

}  // namespace plana::agent
