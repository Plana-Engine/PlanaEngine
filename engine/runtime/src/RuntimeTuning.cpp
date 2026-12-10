// Built-in Tuning domains (engine, render, physics, anim, toon, post-process, ...) registered with the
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

namespace {

// The animation graph, spring bone, surface and input stores still report failures as bool + text; the registry takes
// core::Result.
[[nodiscard]] core::Result<void> ToResult(bool Succeeded, std::string Error) {
    if (Succeeded) {
        return {};
    }
    return core::Fail(core::ErrorCode::InvalidData, std::move(Error));
}

}  // namespace

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void Runtime::RegisterCoreTuningDomains() {
    Self->TuningRegistry.Clear();

    world::RegisterTuningDomain(Self->TuningRegistry, Self->EngineTuning);
    world::RegisterTuningDomain(Self->TuningRegistry, Self->RenderTuning);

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
            std::string Error;
            const bool Read =
                Self->Animation.GetAnimationGraphStore().FromJsonText(core::ToCompactJsonText(Root), Error);
            return ToResult(Read, std::move(Error));
        };
        AnimationGraphEntry.HasProfiles = true;
        AnimationGraphEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view ProfileName) {
            std::string Error;
            const bool Patched = Self->Animation.GetAnimationGraphStore().PatchFromJson(Patch, Error, ProfileName);
            return ToResult(Patched, std::move(Error));
        };
        AnimationGraphEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path) {
                std::string Error;
                const bool Loaded = Self->Animation.GetAnimationGraphStore().LoadFromFile(VfsRef, Path, Error);
                return ToResult(Loaded, std::move(Error));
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
        world::TuningDomainEntry SpringBoneEntry{};
        SpringBoneEntry.Name = "spring_bone";
        SpringBoneEntry.InspectFunction = [this]() {
            return Self->Animation.GetSpringBoneTuning().Inspect();
        };
        SpringBoneEntry.FromJsonFunction = [this](const core::Json& Root) {
            std::string Error;
            const bool Read = Self->Animation.GetSpringBoneTuning().FromJson(Root, Error);
            return ToResult(Read, std::move(Error));
        };
        SpringBoneEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view /*ProfileName*/) {
            std::string Error;
            const bool Patched = Self->Animation.GetSpringBoneTuning().PatchFromJson(Patch, Error);
            return ToResult(Patched, std::move(Error));
        };
        SpringBoneEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path) -> core::Result<void> {
            if (!Self->Animation.GetSpringBoneTuning().LoadFromFile(VfsRef, Path)) {
                return core::Fail(core::ErrorCode::InvalidData, "failed loading spring_bone tuning");
            }
            return {};
        };
        SpringBoneEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path) -> core::Result<void> {
            if (!Self->Animation.GetSpringBoneTuning().SaveToFile(VfsRef, Path)) {
                return core::Fail(core::ErrorCode::IoFailed, "failed saving spring_bone tuning");
            }
            return {};
        };
        SpringBoneEntry.ResetToDefaultsFunction = [this]() {
            Self->Animation.GetSpringBoneTuning().ResetDefaults();
        };
        SpringBoneEntry.GetRevisionFunction = [this]() {
            return Self->Animation.GetSpringBoneTuning().GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(SpringBoneEntry));
    }

    {
        world::TuningDomainEntry SurfacesEntry{};
        SurfacesEntry.Name = "surface_materials";
        SurfacesEntry.InspectFunction = [this]() {
            return Self->Physics.GetSurfaceMaterialTable().Inspect();
        };
        SurfacesEntry.FromJsonFunction = [this](const core::Json& Root) {
            std::string Error;
            const bool Read = Self->Physics.GetSurfaceMaterialTable().FromJson(Root, Error);
            return ToResult(Read, std::move(Error));
        };
        SurfacesEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view /*ProfileName*/) {
            std::string Error;
            const bool Patched = Self->Physics.GetSurfaceMaterialTable().PatchFromJson(Patch, Error);
            return ToResult(Patched, std::move(Error));
        };
        SurfacesEntry.LoadFromFileFunction = [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            std::string Error;
            const bool Loaded = Self->Physics.GetSurfaceMaterialTable().LoadFromFile(VfsRef, Path, Error);
            return ToResult(Loaded, std::move(Error));
        };
        SurfacesEntry.SaveToFileFunction = [this](platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            std::string Error;
            const bool Saved = Self->Physics.GetSurfaceMaterialTable().SaveToFile(VfsRef, Path, Error);
            return ToResult(Saved, std::move(Error));
        };
        SurfacesEntry.ResetToDefaultsFunction = [this]() {
            Self->Physics.GetSurfaceMaterialTable().ResetDefaults();
        };
        SurfacesEntry.GetRevisionFunction = [this]() {
            return Self->Physics.GetSurfaceMaterialTable().GetRevision();
        };
        SurfacesEntry.SnapshotFunction = [this]() {
            return Self->Physics.GetSurfaceMaterialTable().ToJson();
        };
        Self->TuningRegistry.RegisterDomain(std::move(SurfacesEntry));
    }

    {
        world::TuningDomainEntry InputEntry{};
        InputEntry.Name = "input_actions";
        InputEntry.InspectFunction = [this]() {
            return Self->InputActions.Inspect();
        };
        InputEntry.FromJsonFunction = [this](const core::Json& Root) {
            std::string Error;
            const bool Read = Self->InputActions.FromJson(Root, Error);
            return ToResult(Read, std::move(Error));
        };
        InputEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view /*ProfileName*/) {
            std::string Error;
            const bool Patched = Self->InputActions.PatchFromJson(Patch, Error);
            return ToResult(Patched, std::move(Error));
        };
        InputEntry.LoadFromFileFunction = [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            std::string Error;
            const bool Loaded = Self->InputActions.LoadFromFile(VfsRef, Path, Error);
            return ToResult(Loaded, std::move(Error));
        };
        InputEntry.SaveToFileFunction = [this](platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            std::string Error;
            const bool Saved = Self->InputActions.SaveToFile(VfsRef, Path, Error);
            return ToResult(Saved, std::move(Error));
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

}  // namespace plana::runtime
