#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CommandTargets.h"
#include "EditorCommandGroups.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

constexpr std::string_view PathHelp = "The .particle.json effect; empty is the one open by itself";

struct ParticleInspectParams {
    std::string Path;
    bool IncludeSchema = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ParticleInspectParams>()
                .Field("Path", &ParticleInspectParams::Path)
                .Describe(PathHelp)
                .Field("IncludeSchema", &ParticleInspectParams::IncludeSchema)
                .Describe(
                    "Also list every module, renderer and value an effect may hold, with limits and starting values"
                )
                .Build();
        return Descriptor;
    }
};

struct ParticlePatchParams {
    std::string Path;
    core::Json Patch;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ParticlePatchParams>()
                .Field("Path", &ParticlePatchParams::Path)
                .Describe(PathHelp)
                .Field("Patch", &ParticlePatchParams::Patch)
                .Required()
                .Describe(
                    R"(In the shape particle_inspect returns, e.g. {"emitters": {"flames": {"spawn": {"rate_per_sec": 60}, )"
                    R"("init": {"Size": {"m": 0.5}}, "update": {"Drag": null}}, "smoke": null}})"
                )
                .Build();
        return Descriptor;
    }
};

struct ParticleResetParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor = core::TypeBuilder<ParticleResetParams>()
                                                           .Field("Path", &ParticleResetParams::Path)
                                                           .Describe(PathHelp)
                                                           .Build();
        return Descriptor;
    }
};

struct ParticleSaveParams {
    std::string Path;
    std::string TargetPath;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ParticleSaveParams>()
                .Field("Path", &ParticleSaveParams::Path)
                .Describe(PathHelp)
                .Field("TargetPath", &ParticleSaveParams::TargetPath)
                .Describe("Save a copy here instead of the effect's own file")
                .Build();
        return Descriptor;
    }
};

struct ParticleCreateParams {
    std::string Path;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ParticleCreateParams>()
                .Field("Path", &ParticleCreateParams::Path)
                .Required()
                .Describe("The new file, such as game://particles/sparks.particle.json")
                .Build();
        return Descriptor;
    }
};

struct ParticlePlayParams {
    std::string Path;
    std::vector<std::string> OnlyEmitters;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<ParticlePlayParams>()
                .Field("Path", &ParticlePlayParams::Path)
                .Describe(PathHelp)
                .Field("OnlyEmitters", &ParticlePlayParams::OnlyEmitters)
                .Describe("Show only these emitters, to judge them alone; empty shows every one again. Never saved")
                .Build();
        return Descriptor;
    }
};

core::Result<core::Json> HandleParticleInspect(EditorCommandRegistry& Commands, const ParticleInspectParams& Params) {
    const core::Result<std::string> Path = ResolveParticleEffectPath(Commands.GetRuntime(), Params.Path);
    if (!Path) {
        return core::Fail(Path.error());
    }
    const core::Result<runtime::ParticleEffectState> State = Commands.GetRuntime().GetParticleEffectEdits().Read(*Path);
    if (!State) {
        return core::Fail(State.error());
    }
    core::Json Response{
        {"path", *Path},
        {"unsaved", State->Unsaved},
        {"hidden_emitters", State->HiddenEmitters},
        {"effect", runtime::ParticleEffectEdits::KeyByName(State->Root)},
    };
    if (Params.IncludeSchema) {
        Response["schema"] = runtime::ParticleEffectEdits::DescribeValues();
    }
    return Response;
}

core::Result<core::Json> HandleParticlePatch(WorldEditor& Editor, const ParticlePatchParams& Params) {
    const core::Result<std::string> Path = Editor.PatchParticleEffect(Params.Path, Params.Patch);
    if (!Path) {
        return core::Fail(Path.error());
    }
    return core::Json{{"path", *Path}, {"patched", true}};
}

core::Result<core::Json> HandleParticleReset(WorldEditor& Editor, const ParticleResetParams& Params) {
    const core::Result<std::string> Path = Editor.ResetParticleEffect(Params.Path);
    if (!Path) {
        return core::Fail(Path.error());
    }
    return core::Json{{"path", *Path}, {"unsaved", false}};
}

core::Result<core::Json> HandleParticleSave(EditorCommandRegistry& Commands, const ParticleSaveParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const core::Result<std::string> Path = ResolveParticleEffectPath(TargetRuntime, Params.Path);
    if (!Path) {
        return core::Fail(Path.error());
    }
    const std::string& Target = Params.TargetPath.empty() ? *Path : Params.TargetPath;
    const core::Result<std::string> Physical = ResolveAgentWritePath(TargetRuntime, Target);
    if (!Physical) {
        return core::Fail(Physical.error());
    }
    if (core::Result<void> Saved = TargetRuntime.GetParticleEffectEdits().Save(*Path, Target); !Saved) {
        return core::Fail(std::move(Saved).error());
    }
    return core::Json{{"path", Target}, {"saved", true}};
}

core::Result<core::Json> HandleParticleCreate(EditorCommandRegistry& Commands, const ParticleCreateParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    if (const core::Result<std::string> Physical = ResolveAgentWritePath(TargetRuntime, Params.Path); !Physical) {
        return core::Fail(Physical.error());
    }
    if (core::Result<void> Created = TargetRuntime.GetParticleEffectEdits().Create(Params.Path); !Created) {
        return core::Fail(std::move(Created).error());
    }
    return core::Json{{"path", Params.Path}, {"created", true}};
}

core::Result<core::Json> HandleParticlePlay(EditorCommandRegistry& Commands, const ParticlePlayParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    const core::Result<std::string> Path = ResolveParticleEffectPath(TargetRuntime, Params.Path);
    if (!Path) {
        return core::Fail(Path.error());
    }
    const core::Result<runtime::ParticleEffectState> State = TargetRuntime.GetParticleEffectEdits().Read(*Path);
    if (!State) {
        return core::Fail(State.error());
    }
    std::vector<std::string> Hidden;
    std::vector<std::string> Missing = Params.OnlyEmitters;
    for (const core::Json& Emitter : State->Root["emitters"].Elements()) {
        const std::string Name = Emitter.StringOr("name");
        if (std::erase(Missing, Name) == 0u && !Params.OnlyEmitters.empty()) {
            Hidden.push_back(Name);
        }
    }
    if (!Missing.empty()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("no emitter '{}' in '{}'", Missing.front(), *Path));
    }
    if (core::Result<void> Shown = TargetRuntime.GetParticleEffectEdits().HideEmitters(*Path, Hidden); !Shown) {
        return core::Fail(std::move(Shown).error());
    }
    TargetRuntime.GetParticleEffectEdits().RestartAll();
    return core::Json{{"path", *Path}, {"hidden_emitters", Hidden}};
}

}  // namespace

std::vector<EditorCommand> ListParticleCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Query, &HandleParticleInspect>(
            "particle_inspect",
            "Read a particle effect as it plays now, unsaved changes included: emitters by name, their init and "
            "update modules by type. include_schema adds every module, renderer and value there is, with limits, "
            "meaning and the values each starts with"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleParticlePatch>(
            "particle_patch",
            "Change a particle effect live, everywhere it plays: the living particles stay while values change, and "
            "the effect starts over when emitters, max_particles or a renderer change. patch has the shape "
            "particle_inspect returns and only what changes; a value replaces the old one whole (a curve or a "
            "random range too), null removes an emitter, module or value, and a new emitter or module name is added "
            "with its starting values, or as a copy with {\"copy_of\": \"flames\"}; {\"name\": \"embers\"} renames an "
            "emitter. A wrong value is refused and nothing changes. Not written to the file until "
            "particle_save. scene_load of the .particle.json shows the effect alone on a preview stage; "
            "render_record shows how it moves"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleParticleReset>(
            "particle_reset",
            "Drop an effect's unsaved particle_patch changes: it plays from its file again. edit_undo brings them "
            "back"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleParticleSave>(
            "particle_save",
            "Write an effect's particle_patch changes into its .particle.json, or a copy to target_path. Refused "
            "when the file changed on disk meanwhile. Save only when the user asks"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleParticleCreate>(
            "particle_create",
            "Write a new .particle.json with one emitter that has its starting values. scene_load of it shows it alone"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleParticlePlay>(
            "particle_play",
            "Start every playing effect over from its first frame. only_emitters shows just those emitters of this "
            "effect until the next particle_play without it"
        ),
    };
}

}  // namespace plana::agent
