// Built-in Tuning domains (world tuning resources, physics, anim, toon, post-process, ...) registered with the
// TuningDomainRegistry.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/core/Assert.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void Runtime::RegisterCoreTuningDomains() {
    Self->TuningRegistry.Clear();

    world::RegisterWorldTuningDomains(Self->TuningRegistry, Self->ActiveWorld);

    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->Physics.GetCharacterTuning());
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->Physics.GetRagdollTuning());
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->CameraRig.GetCameraTuning());
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->CameraRig.GetFirstPersonCameraTuning());
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->ToonTuning);
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->PostProcessTuning);
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->EnvironmentTuning);

    {
        world::TuningDomainEntry AnimationGraphEntry{};
        AnimationGraphEntry.Name = "animation_graph";
        AnimationGraphEntry.InspectFunction = [this]() {
            return Self->Animation.GetAnimationGraphStore().Inspect();
        };
        AnimationGraphEntry.FromJsonFunction = [this](const core::Json& Root) {
            return Self->Animation.GetAnimationGraphStore().FromJsonText(core::ToCompactJsonText(Root));
        };
        AnimationGraphEntry.HasProfiles = true;
        AnimationGraphEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view ProfileName) {
            return Self->Animation.GetAnimationGraphStore().PatchFromJson(Patch, ProfileName);
        };
        AnimationGraphEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path) {
                return Self->Animation.GetAnimationGraphStore().LoadFromFile(VfsRef, Path);
            };
        AnimationGraphEntry.ResetToDefaultsFunction = [this]() {
            Self->Animation.GetAnimationGraphStore() = anim::AnimationGraphStore{};
        };
        AnimationGraphEntry.GetRevisionFunction = [this]() {
            return Self->Animation.GetAnimationGraphStore().GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(AnimationGraphEntry));
    }

    {
        world::TuningDomainEntry InputEntry{};
        InputEntry.Name = "input_actions";
        InputEntry.InspectFunction = [this]() {
            return Self->InputActions.Inspect();
        };
        InputEntry.FromJsonFunction = [this](const core::Json& Root) {
            return Self->InputActions.FromJson(Root);
        };
        InputEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view /*ProfileName*/) {
            return Self->InputActions.PatchFromJson(Patch);
        };
        InputEntry.LoadFromFileFunction = [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            return Self->InputActions.LoadFromFile(VfsRef, Path);
        };
        InputEntry.SaveToFileFunction = [this](platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            return Self->InputActions.SaveToFile(VfsRef, Path);
        };
        InputEntry.ResetToDefaultsFunction = [this]() {
            Self->InputActions.ResetDefaults();
        };
        InputEntry.GetRevisionFunction = [this]() {
            return Self->InputActions.GetRevision();
        };
        InputEntry.SnapshotFunction = [this]() {
            return Self->InputActions.ToJson();
        };
        Self->TuningRegistry.RegisterDomain(std::move(InputEntry));
    }
}

core::Result<core::Json> Runtime::PatchTuning(
    std::string_view Domain,
    const core::Json& Patch,
    std::string_view ProfileName
) {
    core::Result<core::Json> Patched = Self->TuningRegistry.PatchDomain(Domain, Patch, ProfileName);
    if (Patched) {
        core::Json Change{{"domain", Domain}, {"patch", Patch}};
        if (!ProfileName.empty()) {
            Change["profile"] = ProfileName;
        }
        RecordTuningChange(std::move(Change));
    }
    return Patched;
}

core::Result<void> Runtime::ReplaceTuning(std::string_view Domain, const core::Json& FileJson) {
    const world::TuningDomainEntry* const Entry = Self->TuningRegistry.Find(Domain);
    if (Entry == nullptr || !Entry->FromJsonFunction) {
        return core::Fail(core::ErrorCode::NotFound, std::format("tuning '{}' cannot be replaced here", Domain));
    }
    if (core::Result<void> Replaced = Entry->FromJsonFunction(FileJson); !Replaced) {
        return Replaced;
    }
    RecordTuningChange(core::Json{{"domain", Domain}, {"replace", FileJson}});
    return {};
}

}  // namespace plana::runtime
