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
        EngineEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Self->Tuning.LoadFromJson(Root, OutErr);
        };
        EngineEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Self->Tuning.PatchFromJson(Patch, OutErr);
        };
        EngineEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Self->Tuning.LoadFromFile(VfsRef, Path, OutErr);
            };
        EngineEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Self->Tuning.SaveToFile(VfsRef, Path, OutErr);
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
        AnimGraphEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            if (!Self->Anim.GetGraphStore().LoadFromJsonString(Root.dump())) {
                OutErr = "failed loading animgraph JSON";
                return false;
            }
            return true;
        };
        AnimGraphEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Self->Anim.GetGraphStore().PatchFromJson(Patch, OutErr);
        };
        AnimGraphEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                if (!Self->Anim.GetGraphStore().LoadFromFile(VfsRef, Path)) {
                    OutErr = "failed loading animgraph";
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
        SpringBoneEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Self->Anim.GetSpringBoneTuning().LoadFromJson(Root, OutErr);
        };
        SpringBoneEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Self->Anim.GetSpringBoneTuning().PatchFromJson(Patch, OutErr);
        };
        SpringBoneEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                if (!Self->Anim.GetSpringBoneTuning().LoadFromFile(VfsRef, Path)) {
                    OutErr = "failed loading springbone tuning";
                    return false;
                }
                return true;
            };
        SpringBoneEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                if (!Self->Anim.GetSpringBoneTuning().SaveToFile(VfsRef, Path)) {
                    OutErr = "failed saving springbone tuning";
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
        SurfacesEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Self->Physics.GetSurfaces().LoadFromJson(Root, OutErr);
        };
        SurfacesEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Self->Physics.GetSurfaces().PatchFromJson(Patch, OutErr);
        };
        SurfacesEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Self->Physics.GetSurfaces().LoadFromFile(VfsRef, Path, OutErr);
            };
        SurfacesEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Self->Physics.GetSurfaces().SaveToFile(VfsRef, Path, OutErr);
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
        InputEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Self->InputActions.LoadFromJson(Root, OutErr);
        };
        InputEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Self->InputActions.PatchFromJson(Patch, OutErr);
        };
        InputEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Self->InputActions.LoadFromFile(VfsRef, Path, OutErr);
            };
        InputEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Self->InputActions.SaveToFile(VfsRef, Path, OutErr);
            };
        InputEntry.GetRevisionFn = [this]() {
            return Self->InputActions.GetRevision();
        };
        Self->TuningRegistry.RegisterDomain(std::move(InputEntry));
    }
}

}  // namespace plana::runtime
