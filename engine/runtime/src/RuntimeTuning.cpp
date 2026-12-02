// Built-in Tuning domains (engine, physics, anim, toon, post-process, ...) registered with the TuningDomainRegistry.

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <format>
#include <nlohmann/json.hpp>
#include <thread>

#include "HumanoidRuntimeBridge.h"
#include "plana/core/Assert.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"

namespace plana::runtime {

void Runtime::RegisterCoreTuningDomains() {
    TuningRegistry.Clear();

    {
        world::TuningDomainEntry EngineEntry{};
        EngineEntry.Name = "engine";
        EngineEntry.DisplayName = "Engine & PostFX";
        EngineEntry.ConfigPath = "config/engine_tuning.json";
        EngineEntry.DefaultExpanded = true;
        EngineEntry.InspectFn = [this]() {
            return Tuning.Inspect();
        };
        EngineEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Tuning.LoadFromJson(Root, OutErr);
        };
        EngineEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Tuning.PatchFromJson(Patch, OutErr);
        };
        EngineEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Tuning.LoadFromFile(VfsRef, Path, OutErr);
            };
        EngineEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Tuning.SaveToFile(VfsRef, Path, OutErr);
            };
        EngineEntry.GetRevisionFn = [this]() {
            return Tuning.GetRevision();
        };
        EngineEntry.ProfileTypeDescriptor = &world::EngineTuningParams::DescribeType();
        EngineEntry.EditProfileFn = [this](std::string_view /*ProfileName*/, const std::function<bool(void*)>& EditCb) {
            world::EngineTuningParams& Params = Tuning.GetEngineParamsMutable();
            if (EditCb(&Params)) {
                Tuning.BumpRevision();
                return true;
            }
            return false;
        };
        TuningRegistry.RegisterDomain(std::move(EngineEntry));
    }

    world::RegisterProfiledTuningDomain<physics::VehicleTuningStore, physics::VehicleTuningParams>(
        TuningRegistry,
        "vehicle",
        "Vehicle Physics Tuning",
        "config/vehicle_tuning.json",
        Physics.GetVehicleTuning()
    );
    world::RegisterProfiledTuningDomain<physics::CharacterTuningStore, physics::CharacterTuningParams>(
        TuningRegistry,
        "character",
        "Character Tuning",
        "config/character_tuning.json",
        Physics.GetCharacterTuning()
    );
    world::RegisterProfiledTuningDomain<physics::RagdollTuningStore, physics::RagdollTuningParams>(
        TuningRegistry,
        "ragdoll",
        "Ragdoll Tuning",
        "config/humanoid_ragdoll.ragdoll.json",
        Physics.GetRagdollTuning()
    );
    world::RegisterProfiledTuningDomain<CameraTuningStore, CameraTuningParams>(
        TuningRegistry,
        "camera",
        "Camera Rig Tuning",
        "config/camera_tuning.json",
        CameraRig.GetTuning()
    );
    world::RegisterProfiledTuningDomain<ToonLookStore, ToonLookParams>(
        TuningRegistry,
        "toon",
        "Character Toon Look Tuning",
        "config/character_toon.toon.json",
        ToonLook
    );
    world::RegisterProfiledTuningDomain<PostProcessLookStore, PostProcessLookParams>(
        TuningRegistry,
        "postprocess",
        "Post-Process Look Tuning",
        "config/post_process.postprocess.json",
        PostProcessLook
    );

    {
        world::TuningDomainEntry AnimGraphEntry{};
        AnimGraphEntry.Name = "animgraph";
        AnimGraphEntry.DisplayName = "AnimGraph Tuning";
        AnimGraphEntry.ConfigPath = "config/humanoid_locomotion.animgraph.json";
        AnimGraphEntry.InspectFn = [this]() {
            return Anim.GetGraphStore().Inspect();
        };
        AnimGraphEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            if (!Anim.GetGraphStore().LoadFromJsonString(Root.dump())) {
                OutErr = "failed loading animgraph JSON";
                return false;
            }
            return true;
        };
        AnimGraphEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Anim.GetGraphStore().PatchFromJson(Patch, OutErr);
        };
        AnimGraphEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                if (!Anim.GetGraphStore().LoadFromFile(VfsRef, Path)) {
                    OutErr = "failed loading animgraph";
                    return false;
                }
                return true;
            };
        AnimGraphEntry.GetRevisionFn = [this]() {
            return Anim.GetGraphStore().GetRevision();
        };
        TuningRegistry.RegisterDomain(std::move(AnimGraphEntry));
    }

    {
        world::TuningDomainEntry SpringBoneEntry{};
        SpringBoneEntry.Name = "springbone";
        SpringBoneEntry.DisplayName = "SpringBone Tuning";
        SpringBoneEntry.ConfigPath = "config/humanoid_springbone.springbone.json";
        SpringBoneEntry.InspectFn = [this]() {
            return Anim.GetSpringBoneTuning().Inspect();
        };
        SpringBoneEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Anim.GetSpringBoneTuning().LoadFromJson(Root, OutErr);
        };
        SpringBoneEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Anim.GetSpringBoneTuning().PatchFromJson(Patch, OutErr);
        };
        SpringBoneEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                if (!Anim.GetSpringBoneTuning().LoadFromFile(VfsRef, Path)) {
                    OutErr = "failed loading springbone tuning";
                    return false;
                }
                return true;
            };
        SpringBoneEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                if (!Anim.GetSpringBoneTuning().SaveToFile(VfsRef, Path)) {
                    OutErr = "failed saving springbone tuning";
                    return false;
                }
                return true;
            };
        SpringBoneEntry.GetRevisionFn = [this]() {
            return Anim.GetSpringBoneTuning().GetRevision();
        };
        TuningRegistry.RegisterDomain(std::move(SpringBoneEntry));
    }

    {
        world::TuningDomainEntry SurfacesEntry{};
        SurfacesEntry.Name = "surfaces";
        SurfacesEntry.DisplayName = "Physics Surfaces";
        SurfacesEntry.ConfigPath = "config/physics_surfaces.json";
        SurfacesEntry.InspectFn = [this]() {
            return Physics.GetSurfaces().Inspect();
        };
        SurfacesEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return Physics.GetSurfaces().LoadFromJson(Root, OutErr);
        };
        SurfacesEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return Physics.GetSurfaces().PatchFromJson(Patch, OutErr);
        };
        SurfacesEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Physics.GetSurfaces().LoadFromFile(VfsRef, Path, OutErr);
            };
        SurfacesEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return Physics.GetSurfaces().SaveToFile(VfsRef, Path, OutErr);
            };
        SurfacesEntry.GetRevisionFn = [this]() {
            return Physics.GetSurfaces().GetRevision();
        };
        TuningRegistry.RegisterDomain(std::move(SurfacesEntry));
    }

    {
        world::TuningDomainEntry InputEntry{};
        InputEntry.Name = "input";
        InputEntry.DisplayName = "Input Bindings";
        InputEntry.ConfigPath = "config/input_bindings.json";
        InputEntry.InspectFn = [this]() {
            return InputActions.Inspect();
        };
        InputEntry.LoadFromJsonFn = [this](const nlohmann::json& Root, std::string& OutErr) {
            return InputActions.LoadFromJson(Root, OutErr);
        };
        InputEntry.PatchFromJsonFn = [this](const nlohmann::json& Patch, std::string& OutErr) {
            return InputActions.PatchFromJson(Patch, OutErr);
        };
        InputEntry.LoadFromFileFn =
            [this](const platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return InputActions.LoadFromFile(VfsRef, Path, OutErr);
            };
        InputEntry.SaveToFileFn =
            [this](platform::VirtualFileSystem& VfsRef, std::string_view Path, std::string& OutErr) {
                return InputActions.SaveToFile(VfsRef, Path, OutErr);
            };
        InputEntry.GetRevisionFn = [this]() {
            return InputActions.GetRevision();
        };
        TuningRegistry.RegisterDomain(std::move(InputEntry));
    }
}

}  // namespace plana::runtime
