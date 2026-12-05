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
        EngineEntry.DisplayName = "Engine & PostFX";
        EngineEntry.ConfigPath = "engine://config/engine_tuning.json";
        EngineEntry.DefaultExpanded = true;
        EngineEntry.InspectFunction = [this]() {
            return Self->Tuning.Inspect();
        };
        EngineEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Tuning.LoadFromJson(Root, OutError);
        };
        EngineEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view /*ProfileName*/, std::string& OutError) {
                return Self->Tuning.PatchFromJson(Patch, OutError);
            };
        EngineEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Tuning.LoadFromFile(VfsRef, Path, OutError);
            };
        EngineEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Tuning.SaveToFile(VfsRef, Path, OutError);
            };
        EngineEntry.ResetToDefaultsFunction = [this]() {
            std::string IgnoredError;
            (void)Self->Tuning.LoadFromJson(nlohmann::json::object(), IgnoredError);
        };
        EngineEntry.GetRevisionFunction = [this]() {
            return Self->Tuning.GetRevision();
        };
        EngineEntry.SnapshotFunction = [this]() {
            return Self->Tuning.ToJson();
        };
        EngineEntry.ProfileTypeDescriptor = &world::EngineTuningParams::DescribeType();
        EngineEntry.EditProfileFunction =
            [this](std::string_view /*ProfileName*/, const std::function<bool(void*)>& EditCallback) {
                world::EngineTuningParams& Params = Self->Tuning.GetEngineParamsMutable();
                if (EditCallback(&Params)) {
                    Self->Tuning.BumpRevision();
                    return true;
                }
                return false;
            };
        Self->TuningRegistry.RegisterDomain(std::move(EngineEntry));
    }

    world::RegisterProfiledTuningDomain<physics::VehicleTuningStore, physics::VehicleTuningParams>(
        Self->TuningRegistry,
        "vehicle",
        "Vehicle Physics Tuning",
        "engine://config/vehicle_tuning.json",
        Self->Physics.GetVehicleTuning()
    );
    world::RegisterProfiledTuningDomain<physics::CharacterTuningStore, physics::CharacterTuningParams>(
        Self->TuningRegistry,
        "character",
        "Character Tuning",
        "engine://config/character_tuning.json",
        Self->Physics.GetCharacterTuning()
    );
    world::RegisterProfiledTuningDomain<physics::RagdollTuningStore, physics::RagdollTuningParams>(
        Self->TuningRegistry,
        "ragdoll",
        "Ragdoll Tuning",
        "engine://config/humanoid_ragdoll.ragdoll.json",
        Self->Physics.GetRagdollTuning()
    );
    world::RegisterProfiledTuningDomain<gameplay::CameraTuningStore, gameplay::CameraTuningParams>(
        Self->TuningRegistry,
        "camera",
        "Camera Rig Tuning",
        "engine://config/camera_tuning.json",
        Self->CameraRig.GetTuning()
    );
    world::RegisterProfiledTuningDomain<ToonLookStore, ToonLookParams>(
        Self->TuningRegistry,
        "toon",
        "Character Toon Look Tuning",
        "engine://config/character_toon.toon.json",
        Self->ToonLook
    );
    world::RegisterProfiledTuningDomain<PostProcessLookStore, PostProcessLookParams>(
        Self->TuningRegistry,
        "postprocess",
        "Post-Process Look Tuning",
        "engine://config/post_process.postprocess.json",
        Self->PostProcessLook
    );
    world::RegisterProfiledTuningDomain<EnvironmentLookStore, EnvironmentLookParams>(
        Self->TuningRegistry,
        "environment",
        "Environment (Volumetric Fog) Tuning",
        "engine://config/atmosphere.environment.json",
        Self->EnvironmentLook
    );

    {
        world::TuningDomainEntry AnimationGraphEntry{};
        AnimationGraphEntry.Name = "animgraph";
        AnimationGraphEntry.DisplayName = "AnimationGraph Tuning";
        AnimationGraphEntry.ConfigPath = "engine://config/humanoid_locomotion.animgraph.json";
        AnimationGraphEntry.InspectFunction = [this]() {
            return Self->Animation.GetGraphStore().Inspect();
        };
        AnimationGraphEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Animation.GetGraphStore().LoadFromJsonString(Root.dump(), OutError);
        };
        AnimationGraphEntry.HasProfiles = true;
        AnimationGraphEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view ProfileName, std::string& OutError) {
                return Self->Animation.GetGraphStore().PatchFromJson(Patch, OutError, ProfileName);
            };
        AnimationGraphEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Animation.GetGraphStore().LoadFromFile(VfsRef, Path, OutError)) {
                    return false;
                }
                return true;
            };
        AnimationGraphEntry.ResetToDefaultsFunction = [this]() {
            Self->Animation.GetGraphStore() = anim::AnimationGraphStore{};
        };
        AnimationGraphEntry.GetRevisionFunction = [this]() {
            return Self->Animation.GetGraphStore().GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(AnimationGraphEntry));
    }

    {
        world::TuningDomainEntry SpringBoneEntry{};
        SpringBoneEntry.Name = "springbone";
        SpringBoneEntry.DisplayName = "SpringBone Tuning";
        SpringBoneEntry.ConfigPath = "engine://config/humanoid_springbone.springbone.json";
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
                    OutError = "failed loading springbone tuning";
                    return false;
                }
                return true;
            };
        SpringBoneEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Animation.GetSpringBoneTuning().SaveToFile(VfsRef, Path)) {
                    OutError = "failed saving springbone tuning";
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
        SurfacesEntry.Name = "surfaces";
        SurfacesEntry.DisplayName = "Physics Surfaces";
        SurfacesEntry.ConfigPath = "engine://config/physics_surfaces.json";
        SurfacesEntry.InspectFunction = [this]() {
            return Self->Physics.GetSurfaces().Inspect();
        };
        SurfacesEntry.LoadFromJsonFunction = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Physics.GetSurfaces().LoadFromJson(Root, OutError);
        };
        SurfacesEntry.PatchFromJsonFunction =
            [this](const nlohmann::json& Patch, std::string_view /*ProfileName*/, std::string& OutError) {
                return Self->Physics.GetSurfaces().PatchFromJson(Patch, OutError);
            };
        SurfacesEntry.LoadFromFileFunction =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Physics.GetSurfaces().LoadFromFile(VfsRef, Path, OutError);
            };
        SurfacesEntry.SaveToFileFunction =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Physics.GetSurfaces().SaveToFile(VfsRef, Path, OutError);
            };
        SurfacesEntry.ResetToDefaultsFunction = [this]() {
            Self->Physics.GetSurfaces().ResetDefaults();
        };
        SurfacesEntry.GetRevisionFunction = [this]() {
            return Self->Physics.GetSurfaces().GetRevision();
        };
        SurfacesEntry.SnapshotFunction = [this]() {
            return Self->Physics.GetSurfaces().ToJson();
        };
        Self->TuningRegistry.RegisterDomain(std::move(SurfacesEntry));
    }

    {
        world::TuningDomainEntry InputEntry{};
        InputEntry.Name = "input";
        InputEntry.DisplayName = "Input Bindings";
        InputEntry.ConfigPath = "engine://config/input_bindings.json";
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
