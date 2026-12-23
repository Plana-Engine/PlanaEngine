#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "AgentToolParams.h"
#include "WorldEditor.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

constexpr std::string_view PathHelp = "The .particle.json effect; empty is the one open by itself";

}  // namespace

const core::TypeDescriptor& ParticleInspectParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ParticleInspectParams>()
            .Field("Path", &ParticleInspectParams::Path)
            .Describe(PathHelp)
            .Field("IncludeSchema", &ParticleInspectParams::IncludeSchema)
            .Describe("Also list every module, renderer and value an effect may hold, with limits and starting values")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ParticlePatchParams::DescribeType() {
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

const core::TypeDescriptor& ParticleResetParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ParticleResetParams>().Field("Path", &ParticleResetParams::Path).Describe(PathHelp).Build();
    return Descriptor;
}

const core::TypeDescriptor& ParticleSaveParams::DescribeType() {
    static const core::TypeDescriptor Descriptor = core::TypeBuilder<ParticleSaveParams>()
                                                       .Field("Path", &ParticleSaveParams::Path)
                                                       .Describe(PathHelp)
                                                       .Field("TargetPath", &ParticleSaveParams::TargetPath)
                                                       .Describe("Save a copy here instead of the effect's own file")
                                                       .Build();
    return Descriptor;
}

const core::TypeDescriptor& ParticlePlayParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ParticlePlayParams>()
            .Field("Path", &ParticlePlayParams::Path)
            .Describe(PathHelp)
            .Field("OnlyEmitters", &ParticlePlayParams::OnlyEmitters)
            .Describe("Show only these emitters, to judge them alone; empty shows every one again. Never saved")
            .Build();
    return Descriptor;
}

core::Result<core::Json> EditorCommandRegistry::HandleParticleInspect(const ParticleInspectParams& Params) {
    const core::Result<std::string> Path = ResolveParticleEffectPath(TargetRuntime, Params.Path);
    if (!Path) {
        return core::Fail(Path.error());
    }
    const core::Result<runtime::ParticleEffectState> State = TargetRuntime.GetParticleEffectEdits().Read(*Path);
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

core::Result<core::Json> EditorCommandRegistry::HandleParticlePatch(
    WorldEditor& Editor,
    const ParticlePatchParams& Params
) {
    const core::Result<std::string> Path = Editor.PatchParticleEffect(Params.Path, Params.Patch);
    if (!Path) {
        return core::Fail(Path.error());
    }
    return core::Json{{"path", *Path}, {"patched", true}};
}

core::Result<core::Json> EditorCommandRegistry::HandleParticleReset(
    WorldEditor& Editor,
    const ParticleResetParams& Params
) {
    const core::Result<std::string> Path = Editor.ResetParticleEffect(Params.Path);
    if (!Path) {
        return core::Fail(Path.error());
    }
    return core::Json{{"path", *Path}, {"unsaved", false}};
}

core::Result<core::Json> EditorCommandRegistry::HandleParticleSave(const ParticleSaveParams& Params) {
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

core::Result<core::Json> EditorCommandRegistry::HandleParticlePlay(const ParticlePlayParams& Params) {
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

}  // namespace plana::agent
