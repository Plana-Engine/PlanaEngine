// Built-in Tuning domains (engine, physics, anim, toon, post-process, ...) registered with the TuningDomainRegistry.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "RuntimeImpl.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void Runtime::RegisterCoreTuningDomains() {
    Self->TuningRegistry.Clear();

    {
        world::TuningDomainEntry EngineEntry{};
        EngineEntry.Name = "engine";
        EngineEntry.DefaultExpanded = true;
        EngineEntry.InspectFunction = [this]() {
            return Self->EngineTuning.Inspect();
        };
        EngineEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->EngineTuning.LoadFromJson(Root, OutError);
        };
        EngineEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view /*ProfileName*/, std::string& OutError) {
                return Self->EngineTuning.PatchFromJson(Patch, OutError);
            };
        EngineEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->EngineTuning.LoadFromFile(VfsRef, Path, OutError);
            };
        EngineEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->EngineTuning.SaveToFile(VfsRef, Path, OutError);
            };
        EngineEntry.ResetToDefaultsFunction = [this]() {
            std::string IgnoredError;
            (void)Self->EngineTuning.LoadFromJson(nlohmann::json::object(), IgnoredError);
        };
        EngineEntry.GetRevisionFunction = [this]() {
            return Self->EngineTuning.GetRevision();
        };
        EngineEntry.SnapshotFunction = [this]() {
            return Self->EngineTuning.ToJson();
        };
        EngineEntry.ProfileTypeDescriptor = &world::EngineTuningParams::DescribeType();
        EngineEntry.EditProfileFunction =
            [this](std::string_view /*ProfileName*/, const std::function<bool(void*)>& EditCallback) {
                bool Edited = false;
                Self->EngineTuning.EditEngineParams([&](world::EngineTuningParams& Params) {
                    Edited = EditCallback(&Params);
                });
                return Edited;
            };
        Self->TuningRegistry.RegisterDomain(std::move(EngineEntry));
    }

    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->Physics.GetCharacterTuning());
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->Physics.GetRagdollTuning());
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->CameraRig.GetCameraTuning());
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->ToonTuning);
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->PostProcessTuning);
    world::RegisterProfiledTuningDomain(Self->TuningRegistry, Self->EnvironmentTuning);

    {
        world::TuningDomainEntry AnimationGraphEntry{};
        AnimationGraphEntry.Name = "animation_graph";
        AnimationGraphEntry.InspectFunction = [this]() {
            return Self->Animation.GetAnimationGraphStore().Inspect();
        };
        AnimationGraphEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Animation.GetAnimationGraphStore().LoadFromJsonString(Root.dump(), OutError);
        };
        AnimationGraphEntry.HasProfiles = true;
        AnimationGraphEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view ProfileName, std::string& OutError) {
                return Self->Animation.GetAnimationGraphStore().PatchFromJson(Patch, OutError, ProfileName);
            };
        AnimationGraphEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Animation.GetAnimationGraphStore().LoadFromFile(VfsRef, Path, OutError)) {
                    return false;
                }
                return true;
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
        SpringBoneEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Animation.GetSpringBoneTuning().LoadFromJson(Root, OutError);
        };
        SpringBoneEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view /*ProfileName*/, std::string& OutError) {
                return Self->Animation.GetSpringBoneTuning().PatchFromJson(Patch, OutError);
            };
        SpringBoneEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Animation.GetSpringBoneTuning().LoadFromFile(VfsRef, Path)) {
                    OutError = "failed loading spring_bone tuning";
                    return false;
                }
                return true;
            };
        SpringBoneEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Animation.GetSpringBoneTuning().SaveToFile(VfsRef, Path)) {
                    OutError = "failed saving spring_bone tuning";
                    return false;
                }
                return true;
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
        SurfacesEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Physics.GetSurfaceMaterialTable().LoadFromJson(Root, OutError);
        };
        SurfacesEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view /*ProfileName*/, std::string& OutError) {
                return Self->Physics.GetSurfaceMaterialTable().PatchFromJson(Patch, OutError);
            };
        SurfacesEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Physics.GetSurfaceMaterialTable().LoadFromFile(VfsRef, Path, OutError);
            };
        SurfacesEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Physics.GetSurfaceMaterialTable().SaveToFile(VfsRef, Path, OutError);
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
        InputEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->InputActions.LoadFromJson(Root, OutError);
        };
        InputEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view /*ProfileName*/, std::string& OutError) {
                return Self->InputActions.PatchFromJson(Patch, OutError);
            };
        InputEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->InputActions.LoadFromFile(VfsRef, Path, OutError);
            };
        InputEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->InputActions.SaveToFile(VfsRef, Path, OutError);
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
