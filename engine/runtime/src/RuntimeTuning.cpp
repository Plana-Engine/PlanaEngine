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

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void Runtime::RegisterCoreTuningDomains() {
    Self->TuningRegistry.Clear();

    world::RegisterTuningDomain(Self->TuningRegistry, Self->EngineTuning);
    world::RegisterTuningDomain(Self->TuningRegistry, Self->RenderTuning);
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->RenderQualityTuning);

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
        world::TuningDomainEntry SpringBoneEntry{};
        SpringBoneEntry.Name = "spring_bone";
        SpringBoneEntry.InspectFunction = [this]() {
            return Self->Animation.GetSpringBoneTuning().Inspect();
        };
        SpringBoneEntry.FromJsonFunction = [this](const core::Json& Root) {
            return Self->Animation.GetSpringBoneTuning().FromJson(Root);
        };
        SpringBoneEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view /*ProfileName*/) {
            return Self->Animation.GetSpringBoneTuning().PatchFromJson(Patch);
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
            return Self->Physics.GetSurfaceMaterialTable().FromJson(Root);
        };
        SurfacesEntry.PatchFromJsonFunction = [this](const core::Json& Patch, std::string_view /*ProfileName*/) {
            return Self->Physics.GetSurfaceMaterialTable().PatchFromJson(Patch);
        };
        SurfacesEntry.LoadFromFileFunction = [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            return Self->Physics.GetSurfaceMaterialTable().LoadFromFile(VfsRef, Path);
        };
        SurfacesEntry.SaveToFileFunction = [this](platform::VirtualFileSystem& VfsRef, std::string_view Path) {
            return Self->Physics.GetSurfaceMaterialTable().SaveToFile(VfsRef, Path);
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

}  // namespace plana::runtime
