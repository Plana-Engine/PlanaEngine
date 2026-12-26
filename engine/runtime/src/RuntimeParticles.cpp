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
#include "plana/runtime/Runtime.h"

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

core::Result<core::Json> Runtime::Impl::ReadParticleFile(std::string_view Path, std::string& OutText) const {
    core::Result<std::string> Text = Vfs.ReadText(Path);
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

core::Result<Runtime::Impl::ParticleEdit*> Runtime::Impl::OpenParticleEdit(std::string_view Path) {
    if (const auto Found = ParticleEdits.find(Path); Found != ParticleEdits.end()) {
        return &Found->second;
    }
    if (!Path.ends_with(core::ParticleEffectFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' is not a particle effect: they end in {}", Path, core::ParticleEffectFileSuffix)
        );
    }
    ParticleEdit Opened;
    core::Result<core::Json> Root = ReadParticleFile(Path, Opened.FileText);
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    // The first read is what makes hot reload watch the file.
    if (Particles.GetEffects().GetOrLoad(Path) == nullptr) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}' cannot be played", Path));
    }
    Opened.FileRoot = *Root;
    Opened.Root = *std::move(Root);
    return &ParticleEdits.emplace(std::string(Path), std::move(Opened)).first->second;
}

core::Result<void> Runtime::Impl::ShowParticleEdit(std::string_view Path, const ParticleEdit& Edit) {
    auto* const Instances = ActiveWorld.TryGetResource<particles::ParticleInstances>();
    particles::ParticleInstances None;
    if (core::Result<void> Shown = Particles.EditEffect(
            Instances != nullptr ? *Instances : None,
            Path,
            Edit.HiddenEmitters.empty() ? Edit.Root : WithoutEmitters(Edit.Root, Edit.HiddenEmitters)
        );
        !Shown) {
        return Shown;
    }
    PlayOpenEffectAsItEnds(Path);
    return {};
}

core::Result<void> Runtime::Impl::TakeParticleFile(std::string_view Path, const core::Json& Root) {
    if (core::Result<void> Taken = Particles.GetEffects().FromJson(Path, Root); !Taken) {
        return Taken;
    }
    PlayOpenEffectAsItEnds(Path);
    return {};
}

void Runtime::Impl::PlayOpenEffectAsItEnds(std::string_view Path) {
    const auto Effect = Path == WatchedSceneLogicalPath ? Particles.GetEffects().GetOrLoad(Path) : nullptr;
    if (Effect != nullptr) {
        UpdateParticlePreview(ActiveWorld, *Effect);
    }
}

core::Result<void> Runtime::Impl::ReloadParticleFile(std::string_view Path, const core::Json& Root) {
    const auto Found = ParticleEdits.find(Path);
    if (Found != ParticleEdits.end() && Found->second.IsUnsaved() && !(Root == Found->second.Root)) {
        return core::Fail(
            core::ErrorCode::Refused,
            "it has unsaved changes here; particle_reset drops them and takes the file"
        );
    }
    if (core::Result<void> Reloaded = TakeParticleFile(Path, Root); !Reloaded) {
        return Reloaded;
    }
    if (Found != ParticleEdits.end()) {
        ParticleEdits.erase(Found);
    }
    return {};
}

std::string Runtime::FindOpenParticleEffect() const {
    const std::string& Open = Self->WatchedSceneLogicalPath;
    return Open.ends_with(core::ParticleEffectFileSuffix) ? Open : std::string{};
}

core::Result<ParticleEffectState> Runtime::ReadParticleEffect(std::string_view Path) const {
    if (const auto Found = Self->ParticleEdits.find(Path); Found != Self->ParticleEdits.end()) {
        const Impl::ParticleEdit& Edit = Found->second;
        return ParticleEffectState{
            .Root = Edit.Root,
            .Unsaved = Edit.IsUnsaved(),
            .HiddenEmitters = {Edit.HiddenEmitters.begin(), Edit.HiddenEmitters.end()},
        };
    }
    std::string Text;
    core::Result<core::Json> Root = Self->ReadParticleFile(Path, Text);
    if (!Root) {
        return core::Fail(std::move(Root).error());
    }
    return ParticleEffectState{.Root = *std::move(Root)};
}

core::Result<void> Runtime::EditParticleEffect(std::string_view Path, const core::Json& Root) {
    if (const auto Parsed = particles::ParseParticleEffect(Root, Path); !Parsed) {
        return core::Fail(Parsed.error());
    }
    core::Result<Impl::ParticleEdit*> Edit = Self->OpenParticleEdit(Path);
    if (!Edit) {
        return core::Fail(std::move(Edit).error());
    }
    Impl::ParticleEdit& Target = **Edit;
    Target.Root = Root;
    std::erase_if(Target.HiddenEmitters, [&Root](const std::string& Hidden) {
        return std::ranges::none_of(Root["emitters"].Elements(), [&Hidden](const core::Json& Emitter) {
            return Emitter.StringOr("name") == Hidden;
        });
    });
    if (Target.HiddenEmitters.size() == Root["emitters"].Size()) {
        Target.HiddenEmitters.clear();
    }
    return Self->ShowParticleEdit(Path, Target);
}

core::Result<void> Runtime::PatchParticleEffect(std::string_view Path, const core::Json& Patch) {
    const core::Result<ParticleEffectState> Current = ReadParticleEffect(Path);
    if (!Current) {
        return core::Fail(Current.error());
    }
    const core::Result<core::Json> Patched = particles::PatchParticleEffect(Current->Root, Patch);
    if (!Patched) {
        return core::Fail(Patched.error());
    }
    return EditParticleEffect(Path, *Patched);
}

core::Result<void> Runtime::RevertParticleEffectEdit(
    std::string_view Path,
    const core::Json& Before,
    const core::Json& After
) {
    const core::Result<ParticleEffectState> Current = ReadParticleEffect(Path);
    if (!Current) {
        return core::Fail(Current.error());
    }
    return EditParticleEffect(Path, particles::RevertParticleEffectEdit(Before, After, Current->Root));
}

core::Result<void> Runtime::SaveParticleEffect(std::string_view Path, std::string_view TargetPath) {
    core::Result<Impl::ParticleEdit*> Opened = Self->OpenParticleEdit(Path);
    if (!Opened) {
        return core::Fail(std::move(Opened).error());
    }
    Impl::ParticleEdit& Edit = **Opened;
    if (!TargetPath.ends_with(core::ParticleEffectFileSuffix)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("an effect is saved to a file ending in {}", core::ParticleEffectFileSuffix)
        );
    }
    const bool OwnFile = TargetPath == Path;
    if (OwnFile) {
        const core::Result<std::string> OnDisk = Self->Vfs.ReadText(Path);
        if (OnDisk && *OnDisk != Edit.FileText) {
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
    std::string Text = core::ToCanonicalJsonText(Edit.Root);
    if (core::Result<void> Written = Self->Vfs.WriteTextAtomic(TargetPath, Text); !Written) {
        return core::Fail(std::move(Written).error().WithContext("particle effect"));
    }
    if (!OwnFile) {
        return {};
    }
    Edit.FileText = std::move(Text);
    Edit.FileRoot = Edit.Root;
    if (Self->Config.EnableHotReload) {
        WatchForHotReload(Self->Watcher, Path, Self->Vfs.LooseFilePath(Path));
    }
    return {};
}

core::Result<void> Runtime::ResetParticleEffect(std::string_view Path) {
    const auto Found = Self->ParticleEdits.find(Path);
    if (Found == Self->ParticleEdits.end()) {
        return {};
    }
    std::string Text;
    const core::Result<core::Json> Root = Self->ReadParticleFile(Path, Text);
    if (!Root) {
        return core::Fail(Root.error());
    }
    Self->ParticleEdits.erase(Found);
    return Self->TakeParticleFile(Path, *Root);
}

std::vector<std::string> Runtime::ListUnsavedParticleEffects() const {
    std::vector<std::string> Paths;
    for (const auto& [Path, Edit] : Self->ParticleEdits) {
        if (Edit.IsUnsaved()) {
            Paths.push_back(Path);
        }
    }
    return Paths;
}

core::Json Runtime::DescribeUnsavedParticleEffects() const {
    core::Json Effects = core::Json::MakeObject();
    for (const auto& [Path, Edit] : Self->ParticleEdits) {
        if (Edit.IsUnsaved()) {
            Effects[Path] = Edit.Root;
        }
    }
    return Effects;
}

std::vector<std::string> Runtime::RestoreUnsavedParticleEffects(const core::Json& Effects) {
    std::vector<std::string> Problems;
    for (const auto& [Path, Effect] : Effects.Members()) {
        if (const core::Result<void> Edited = EditParticleEffect(Path, Effect); !Edited) {
            Problems.push_back(std::format("unsaved changes to '{}': {}", Path, Edited.error().Message));
        }
    }
    return Problems;
}

core::Result<void> Runtime::HideParticleEmitters(std::string_view Path, const std::vector<std::string>& Names) {
    core::Result<Impl::ParticleEdit*> Opened = Self->OpenParticleEdit(Path);
    if (!Opened) {
        return core::Fail(std::move(Opened).error());
    }
    Impl::ParticleEdit& Edit = **Opened;
    const std::span<const core::Json> Emitters = std::as_const(Edit.Root)["emitters"].Elements();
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
    Edit.HiddenEmitters = std::move(Hidden);
    return Self->ShowParticleEdit(Path, Edit);
}

void Runtime::RestartParticleEffects() {
    if (auto* const Instances = Self->ActiveWorld.TryGetResource<particles::ParticleInstances>()) {
        particles::ParticleSimulation::Clear(*Instances);
    }
}

core::Json Runtime::DescribeParticleEffectValues() {
    return particles::BuildParticleEffectSchema();
}

core::Json Runtime::KeyParticleEffectByName(const core::Json& Root) {
    return particles::ToKeyedParticleEffect(Root);
}

}  // namespace plana::runtime
