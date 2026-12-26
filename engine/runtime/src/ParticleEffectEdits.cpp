#include "plana/runtime/ParticleEffectEdits.h"

#include <algorithm>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "PreviewStage.h"
#include "RuntimeImpl.h"
#include "plana/core/AssetPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/particles/ParticleEffectPatch.h"
#include "plana/particles/ParticleSimulation.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

[[nodiscard]] core::Json WithoutEmitters(const core::Json& Root, const std::set<std::string, std::less<>>& Hidden) {
    core::Json Shown = Root;
    core::Json Emitters = core::Json::MakeArray();
    for (const core::Json& Emitter : Root["emitters"].Elements()) {
        if (!Hidden.contains(Emitter.StringOr("name"))) {
            Emitters.PushBack(Emitter);
        }
    }
    Shown["emitters"] = std::move(Emitters);
    return Shown;
}

}  // namespace

core::Result<core::Json> ParticleEffectEdits::ReadFile(std::string_view Path, std::string& OutText) const {
    core::Result<std::string> Text = Uses.Vfs.ReadText(Path);
    if (!Text) {
        return core::Fail(std::move(Text).error().WithContext("particle effect"));
    }
    core::Result<core::Json> Root = core::Json::Parse(*Text);
    if (!Root) {
        return core::Fail(std::move(Root).error().WithContext(std::format("'{}' is not valid JSON", Path)));
    }
    if (const auto Parsed = particles::ParseParticleEffect(*Root, Path); !Parsed) {
        return core::Fail(Parsed.error().WithContext(std::format("particle effect '{}'", Path)));
    }
    OutText = *std::move(Text);
    return *std::move(Root);
}

core::Result<ParticleEffectEdits::OpenEffect*> ParticleEffectEdits::Open(std::string_view Path) {
    if (const auto Found = OpenEffects.find(Path); Found != OpenEffects.end()) {
        return &Found->second;
    }
    if (!Path.ends_with(core::ParticleEffectFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' is not a particle effect: they end in {}", Path, core::ParticleEffectFileSuffix)
        );
    }
    OpenEffect Opened;
    core::Result<core::Json> Root = ReadFile(Path, Opened.FileText);
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    // The first read is what makes hot reload watch the file.
    if (Uses.Particles.GetEffects().GetOrLoad(Path) == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' cannot be played", Path));
    }
    Opened.FileRoot = *Root;
    Opened.Root = *std::move(Root);
    return &OpenEffects.emplace(std::string(Path), std::move(Opened)).first->second;
}

core::Result<void> ParticleEffectEdits::Show(std::string_view Path, const OpenEffect& Effect) {
    auto* const Instances = Uses.ActiveWorld.TryGetResource<particles::ParticleInstances>();
    particles::ParticleInstances None;
    if (core::Result<void> Shown = Uses.Particles.EditEffect(
            Instances != nullptr ? *Instances : None,
            Path,
            Effect.HiddenEmitters.empty() ? Effect.Root : WithoutEmitters(Effect.Root, Effect.HiddenEmitters)
        );
        !Shown) {
        return Shown;
    }
    PlayOpenEffectAsItEnds(Path);
    return {};
}

core::Result<void> ParticleEffectEdits::TakeFile(std::string_view Path, const core::Json& Root) {
    if (core::Result<void> Taken = Uses.Particles.GetEffects().FromJson(Path, Root); !Taken) {
        return Taken;
    }
    PlayOpenEffectAsItEnds(Path);
    return {};
}

void ParticleEffectEdits::PlayOpenEffectAsItEnds(std::string_view Path) {
    const auto Effect = Path == Uses.OpenScenePath ? Uses.Particles.GetEffects().GetOrLoad(Path) : nullptr;
    if (Effect != nullptr) {
        UpdateParticlePreview(Uses.ActiveWorld, *Effect);
    }
}

core::Result<void> ParticleEffectEdits::ReloadFile(std::string_view Path, const core::Json& Root) {
    const auto Found = OpenEffects.find(Path);
    if (Found != OpenEffects.end() && Found->second.IsUnsaved() && !(Root == Found->second.Root)) {
        return core::Fail(
            core::ErrorCode::Refused,
            "it has unsaved changes here; particle_reset drops them and takes the file"
        );
    }
    if (core::Result<void> Reloaded = TakeFile(Path, Root); !Reloaded) {
        return Reloaded;
    }
    if (Found != OpenEffects.end()) {
        OpenEffects.erase(Found);
    }
    return {};
}

core::Result<ParticleEffectState> ParticleEffectEdits::Read(std::string_view Path) const {
    if (const auto Found = OpenEffects.find(Path); Found != OpenEffects.end()) {
        const OpenEffect& Effect = Found->second;
        return ParticleEffectState{
            .Root = Effect.Root,
            .Unsaved = Effect.IsUnsaved(),
            .HiddenEmitters = {Effect.HiddenEmitters.begin(), Effect.HiddenEmitters.end()},
        };
    }
    std::string Text;
    core::Result<core::Json> Root = ReadFile(Path, Text);
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    return ParticleEffectState{.Root = *std::move(Root)};
}

core::Result<void> ParticleEffectEdits::Edit(std::string_view Path, const core::Json& Root) {
    if (const auto Parsed = particles::ParseParticleEffect(Root, Path); !Parsed) {
        return core::Fail(Parsed.error());
    }
    core::Result<OpenEffect*> Effect = Open(Path);
    if (!Effect) {
        return core::Fail(std::move(Effect).error());
    }
    OpenEffect& Target = **Effect;
    Target.Root = Root;
    std::erase_if(Target.HiddenEmitters, [&Root](const std::string& Hidden) {
        return std::ranges::none_of(Root["emitters"].Elements(), [&Hidden](const core::Json& Emitter) {
            return Emitter.StringOr("name") == Hidden;
        });
    });
    if (Target.HiddenEmitters.size() == Root["emitters"].Size()) {
        Target.HiddenEmitters.clear();
    }
    return Show(Path, Target);
}

core::Result<void> ParticleEffectEdits::Patch(std::string_view Path, const core::Json& Changes) {
    const core::Result<ParticleEffectState> Current = Read(Path);
    if (!Current) {
        return core::Fail(Current.error());
    }
    const core::Result<core::Json> Patched = particles::PatchParticleEffect(Current->Root, Changes);
    if (!Patched) {
        return core::Fail(Patched.error());
    }
    return Edit(Path, *Patched);
}

core::Result<void> ParticleEffectEdits::Revert(
    std::string_view Path,
    const core::Json& Before,
    const core::Json& After
) {
    const core::Result<ParticleEffectState> Current = Read(Path);
    if (!Current) {
        return core::Fail(Current.error());
    }
    return Edit(Path, particles::RevertParticleEffectEdit(Before, After, Current->Root));
}

core::Result<void> ParticleEffectEdits::Create(std::string_view Path) {
    if (!Path.ends_with(core::ParticleEffectFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("a particle effect's file ends in {}", core::ParticleEffectFileSuffix)
        );
    }
    if (Uses.Vfs.Exists(Path)) {
        return core::Fail(core::ErrorCode::Refused, std::format("'{}' already exists; pick another name", Path));
    }
    const core::Json Empty{
        {"schema_version", particles::ParticleEffectSchemaVersion},
        {"emitters", core::Json::MakeArray()},
    };
    const core::Json OneEmitter{{"emitters", {{"emitter", core::Json::MakeObject()}}}};
    const core::Result<core::Json> Made = particles::PatchParticleEffect(Empty, OneEmitter);
    if (!Made) {
        return core::Fail(Made.error());
    }
    return Uses.Vfs.WriteTextAtomic(Path, core::ToCanonicalJsonText(*Made));
}

core::Result<void> ParticleEffectEdits::Save(std::string_view Path, std::string_view TargetPath) {
    core::Result<OpenEffect*> Opened = Open(Path);
    if (!Opened) {
        return core::Fail(std::move(Opened).error());
    }
    OpenEffect& Effect = **Opened;
    if (!TargetPath.ends_with(core::ParticleEffectFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("an effect is saved to a file ending in {}", core::ParticleEffectFileSuffix)
        );
    }
    const bool OwnFile = TargetPath == Path;
    if (OwnFile) {
        const core::Result<std::string> OnDisk = Uses.Vfs.ReadText(Path);
        if (OnDisk && *OnDisk != Effect.FileText) {
            return core::Fail(
                core::ErrorCode::Refused,
                std::format(
                    "'{}' changed on disk since it was opened here, so nothing was written; save to another path to "
                    "keep these changes, or particle_reset to take the file",
                    Path
                )
            );
        }
    }
    std::string Text = core::ToCanonicalJsonText(Effect.Root);
    if (core::Result<void> Written = Uses.Vfs.WriteTextAtomic(TargetPath, Text); !Written) {
        return core::Fail(std::move(Written).error().WithContext("particle effect"));
    }
    if (!OwnFile) {
        return {};
    }
    Effect.FileText = std::move(Text);
    Effect.FileRoot = Effect.Root;
    if (Uses.Config.EnableHotReload) {
        WatchForHotReload(Uses.Watcher, Path, Uses.Vfs.LooseFilePath(Path));
    }
    return {};
}

core::Result<void> ParticleEffectEdits::Reset(std::string_view Path) {
    const auto Found = OpenEffects.find(Path);
    if (Found == OpenEffects.end()) {
        return {};
    }
    std::string Text;
    const core::Result<core::Json> Root = ReadFile(Path, Text);
    if (!Root) {
        return core::Fail(Root.error());
    }
    OpenEffects.erase(Found);
    return TakeFile(Path, *Root);
}

void ParticleEffectEdits::Forget(std::string_view Path) {
    if (const auto Found = OpenEffects.find(Path); Found != OpenEffects.end()) {
        OpenEffects.erase(Found);
    }
}

std::vector<std::string> ParticleEffectEdits::ListUnsaved() const {
    std::vector<std::string> Paths;
    for (const auto& [Path, Effect] : OpenEffects) {
        if (Effect.IsUnsaved()) {
            Paths.push_back(Path);
        }
    }
    return Paths;
}

core::Json ParticleEffectEdits::DescribeUnsaved() const {
    core::Json Effects = core::Json::MakeObject();
    for (const auto& [Path, Effect] : OpenEffects) {
        if (Effect.IsUnsaved()) {
            Effects[Path] = Effect.Root;
        }
    }
    return Effects;
}

std::vector<std::string> ParticleEffectEdits::RestoreUnsaved(const core::Json& Effects) {
    std::vector<std::string> Problems;
    for (const auto& [Path, Effect] : Effects.Members()) {
        if (const core::Result<void> Edited = Edit(Path, Effect); !Edited) {
            Problems.push_back(std::format("unsaved changes to '{}': {}", Path, Edited.error().Message));
        }
    }
    return Problems;
}

core::Result<void> ParticleEffectEdits::HideEmitters(std::string_view Path, const std::vector<std::string>& Names) {
    core::Result<OpenEffect*> Opened = Open(Path);
    if (!Opened) {
        return core::Fail(std::move(Opened).error());
    }
    OpenEffect& Effect = **Opened;
    const std::span<const core::Json> Emitters = std::as_const(Effect.Root)["emitters"].Elements();
    for (const std::string& Name : Names) {
        if (std::ranges::none_of(Emitters, [&Name](const core::Json& Emitter) {
                return Emitter.StringOr("name") == Name;
            })) {
            return core::Fail(core::ErrorCode::NotFound, std::format("no emitter '{}' in '{}'", Name, Path));
        }
    }
    std::set<std::string, std::less<>> Hidden(Names.begin(), Names.end());
    if (Hidden.size() == Emitters.size()) {
        return core::Fail(core::ErrorCode::InvalidData, "at least one emitter has to stay shown");
    }
    Effect.HiddenEmitters = std::move(Hidden);
    return Show(Path, Effect);
}

void ParticleEffectEdits::RestartAll() {
    if (auto* const Instances = Uses.ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
        particles::ParticleSimulation::Clear(*Instances);
    }
}

core::Json ParticleEffectEdits::DescribeValues() {
    return particles::BuildParticleEffectSchema();
}

core::Json ParticleEffectEdits::KeyByName(const core::Json& Root) {
    return particles::ToKeyedParticleEffect(Root);
}

}  // namespace plana::runtime
