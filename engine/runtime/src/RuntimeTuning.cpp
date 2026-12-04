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
        EngineEntry.InspectFn = [this]() {
            return Self->Tuning.Inspect();
        };
        EngineEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Tuning.LoadFromJson(Root, OutError);
        };
        EngineEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutError) {
            return Self->Tuning.PatchFromJson(Patch, OutError);
        };
        EngineEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Tuning.LoadFromFile(VfsRef, Path, OutError);
            };
        EngineEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Tuning.SaveToFile(VfsRef, Path, OutError);
            };
        EngineEntry.GetRevisionFn = [this]() {
            return Self->Tuning.GetRevision();
        };
        EngineEntry.ProfileTypeDescriptor = &world::EngineTuningParams::DescribeType();
        EngineEntry.EditProfileFn = [this](std::string_view /*ProfileName*/, const std::function<bool(void*)>& EditCb) {
            world::EngineTuningParams& Params = Self->Tuning.GetEngineParamsMutable();
            if (EditCb(&Params)) {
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
    world::RegisterProfiledTuningDomain<CameraTuningStore, CameraTuningParams>(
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
        world::TuningDomainEntry AnimGraphEntry{};
        AnimGraphEntry.Name = "animgraph";
        AnimGraphEntry.DisplayName = "AnimGraph Tuning";
        AnimGraphEntry.ConfigPath = "engine://config/humanoid_locomotion.animgraph.json";
        AnimGraphEntry.InspectFn = [this]() {
            return Self->Anim.GetGraphStore().Inspect();
        };
        AnimGraphEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutError) {
            if (!Self->Anim.GetGraphStore().LoadFromJsonString(Root.dump())) {
                OutError = "failed loading animgraph JSON";
                return false;
            }
            return true;
        };
        AnimGraphEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutError) {
            return Self->Anim.GetGraphStore().PatchFromJson(Patch, OutError);
        };
        AnimGraphEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Anim.GetGraphStore().LoadFromFile(VfsRef, Path)) {
                    OutError = "failed loading animgraph";
                    return false;
                }
                return true;
            };
        AnimGraphEntry.GetRevisionFn = [this]() {
            return Self->Anim.GetGraphStore().GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(AnimGraphEntry));
    }

    {
        world::TuningDomainEntry SpringBoneEntry{};
        SpringBoneEntry.Name = "springbone";
        SpringBoneEntry.DisplayName = "SpringBone Tuning";
        SpringBoneEntry.ConfigPath = "engine://config/humanoid_springbone.springbone.json";
        SpringBoneEntry.InspectFn = [this]() {
            return Self->Anim.GetSpringBoneTuning().Inspect();
        };
        SpringBoneEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Anim.GetSpringBoneTuning().LoadFromJson(Root, OutError);
        };
        SpringBoneEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutError) {
            return Self->Anim.GetSpringBoneTuning().PatchFromJson(Patch, OutError);
        };
        SpringBoneEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Anim.GetSpringBoneTuning().LoadFromFile(VfsRef, Path)) {
                    OutError = "failed loading springbone tuning";
                    return false;
                }
                return true;
            };
        SpringBoneEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                if (!Self->Anim.GetSpringBoneTuning().SaveToFile(VfsRef, Path)) {
                    OutError = "failed saving springbone tuning";
                    return false;
                }
                return true;
            };
        SpringBoneEntry.GetRevisionFn = [this]() {
            return Self->Anim.GetSpringBoneTuning().GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(SpringBoneEntry));
    }

    {
        world::TuningDomainEntry SurfacesEntry{};
        SurfacesEntry.Name = "surfaces";
        SurfacesEntry.DisplayName = "Physics Surfaces";
        SurfacesEntry.ConfigPath = "engine://config/physics_surfaces.json";
        SurfacesEntry.InspectFn = [this]() {
            return Self->Physics.GetSurfaces().Inspect();
        };
        SurfacesEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->Physics.GetSurfaces().LoadFromJson(Root, OutError);
        };
        SurfacesEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutError) {
            return Self->Physics.GetSurfaces().PatchFromJson(Patch, OutError);
        };
        SurfacesEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Physics.GetSurfaces().LoadFromFile(VfsRef, Path, OutError);
            };
        SurfacesEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->Physics.GetSurfaces().SaveToFile(VfsRef, Path, OutError);
            };
        SurfacesEntry.GetRevisionFn = [this]() {
            return Self->Physics.GetSurfaces().GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(SurfacesEntry));
    }

    {
        world::TuningDomainEntry InputEntry{};
        InputEntry.Name = "input";
        InputEntry.DisplayName = "Input Bindings";
        InputEntry.ConfigPath = "engine://config/input_bindings.json";
        InputEntry.InspectFn = [this]() {
            return Self->InputActions.Inspect();
        };
        InputEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutError) {
            return Self->InputActions.LoadFromJson(Root, OutError);
        };
        InputEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutError) {
            return Self->InputActions.PatchFromJson(Patch, OutError);
        };
        InputEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->InputActions.LoadFromFile(VfsRef, Path, OutError);
            };
        InputEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutError) {
                return Self->InputActions.SaveToFile(VfsRef, Path, OutError);
            };
        InputEntry.GetRevisionFn = [this]() {
            return Self->InputActions.GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(InputEntry));
    }
}

}  // namespace plana::runtime
