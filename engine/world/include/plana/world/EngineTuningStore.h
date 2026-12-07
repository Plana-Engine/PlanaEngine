#pragma once

#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <utility>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::world {

enum class TuningToneMapOperator : u8 {
    Aces = 0,
    Agx = 1,
    Neutral = 2,
    Gt = 3,
    AgxPunchy = 4,
    Gt7 = 5,
    TonyMcMapface = 6,
};

enum class TuningAntiAliasingMode : u8 {
    None = 0,
    Fxaa = 1,
    Taa = 2,
};

// What the viewport shows instead of the final lit image (DevTools View menu, agent render_capture). Values are the
// GPU constants render::interop::VisualizationMode* (RenderSync.cpp maps each one); append new modes.
enum class TuningVisualizationMode : u8 {
    Lit = 0,
    WorldNormal = 1,
    OrmMaterial = 2,
    CsmCascades = 3,
    // Screen-space occlusion: red = AO visibility, green = sun contact shadow visibility (black when both are off).
    ScreenOcclusion = 4,
    ToonRamp = 5,
    ToonShadow = 6,
    ToonFaceSdf = 7,
    PartRole = 8,
    Unlit = 9,
    BaseColor = 10,
    LightingOnly = 11,
    DetailLighting = 12,
    Roughness = 13,
    Metallic = 14,
    ShadingModel = 15,
    Wireframe = 16,
    MeshLod = 17,
    SceneDepth = 18,
    MotionVectors = 19,
    LightComplexity = 20,
};

// Data-driven simulation, camera, PBR, and post-processing parameters loaded from declarative JSON
// (no C++ magic-number hardcoding; supports zero-restart Hot Reload and runtime patching).
struct EngineTuningParams {
    f64 SimulationSpeedScale = 1.0;
    f32 CameraMoveSpeed = 8.0f;
    f32 CameraSprintMultiplier = 2.5f;
    f32 CameraLookSensitivity = 0.0025f;
    f32 AmbientIntensity = 1.0f;
    bool DrawWorldOriginAxes = false;

    // Rendering & Post-Processing Tuning
    TuningToneMapOperator ToneMapper = TuningToneMapOperator::Neutral;
    TuningAntiAliasingMode AntiAliasing = TuningAntiAliasingMode::Fxaa;
    bool AutoExposureEnabled = true;
    // Stops on top of the camera's EV100 (positive = brighter); auto-exposure stays within [Min, Max] stops.
    f32 ExposureCompensationEv = 0.0f;
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;
    f32 ExposureAdaptationSpeed = 3.0f;
    bool GpuCullingEnabled = true;
    bool OcclusionCullingEnabled = true;
    TuningVisualizationMode VisualizationMode = TuningVisualizationMode::Lit;

    // Physics Debug Visualization Tuning
    bool DrawPhysicsColliders = false;
    bool DrawPhysicsContacts = false;
    bool DrawPhysicsVelocities = false;
    bool DrawPhysicsConstraints = false;

    // Humanoid LOD & Skeleton Debug Tuning
    f32 MeshLodBias = 1.0f;
    i32 ForceMeshLod = -1;
    bool EnableAnimationLodThrottling = true;
    f32 AnimationLodHalfRateDistanceM = 28.0f;
    f32 AnimationLodQuarterRateDistanceM = 55.0f;
    bool DrawHumanoidSkeleton = false;

    // Local light shadows: at most this many CastShadows spot or point lights get tiles (0..8), in a square depth
    // atlas (a point light takes six tiles).
    i32 LocalShadowMaxLights = 8;
    i32 LocalShadowAtlasResolution = 2048;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

class EngineTuningStore {
public:
    EngineTuningStore();

    [[nodiscard]] const EngineTuningParams& GetEngineParams() const noexcept {
        return EngineParams;
    }
    // The one way to change engine tuning in code: Edit gets the params, then the revision goes up so the renderer
    // and other readers that cache on GetRevision() pick the change up.
    template <typename EditFunction>
    void EditEngineParams(EditFunction&& Edit) {
        std::forward<EditFunction>(Edit)(EngineParams);
        ++Revision;
    }
    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    [[nodiscard]] nlohmann::json ToJson() const;
    // Replaces every value from the file format (`schema_version` / `engine`).
    [[nodiscard]] bool LoadFromJson(const nlohmann::json& RootJson, std::string& OutError);
    // Patches engine fields: a JSON object of EngineTuningParams fields, never the file format.
    [[nodiscard]] bool PatchFromJson(const nlohmann::json& FieldPatch, std::string& OutError);

    [[nodiscard]] bool LoadFromFile(
        const platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    );
    [[nodiscard]] bool SaveToFile(
        platform::VirtualFileSystem& Vfs,
        std::string_view LogicalOrPhysicalPath,
        std::string& OutError
    ) const;

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    EngineTuningParams EngineParams{};
    u64 Revision = 0;
};

}  // namespace plana::world
