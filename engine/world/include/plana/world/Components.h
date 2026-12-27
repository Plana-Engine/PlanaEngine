#pragma once

#include <limits>
#include <string>
#include <type_traits>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SkinningPalette.h"

namespace plana::runtime {
struct RuntimeWriteKey;
}  // namespace plana::runtime
namespace plana::render_extract {
struct RenderExtractWriteKey;
}  // namespace plana::render_extract
namespace plana::gameplay {
struct GameplayWriteKey;
}  // namespace plana::gameplay

namespace plana::world {

struct NameComponent {
    std::string Name;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TagComponent {
    using AuthoringOnly = std::true_type;
    std::string Tag;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ChildOfComponent {
    using WriteByValue = void;
    EntityRef Parent{};

    bool operator==(const ChildOfComponent& Other) const noexcept {
        return Parent.Id == Other.Parent.Id;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The entity it is attached to; invalid for one attached to nothing.
template <typename WorldType>
[[nodiscard]] EntityId ParentOf(WorldType& World, EntityId Entity) {
    const auto* Parent = World.template TryGet<ChildOfComponent>(Entity);
    return Parent != nullptr ? World.Resolve(Parent->Parent) : EntityId{};
}

}  // namespace plana::world

namespace plana::anim {
struct AnimationWriteKey;
}  // namespace plana::anim

namespace plana::world {

struct BoneSocketComponent {
    core::StringId SocketName;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct BoneSocketRuntimeComponent {
    using WriteByValue = void;
    using WriteKey = anim::AnimationWriteKey;
    using RuntimeOf = BoneSocketComponent;

    bool Found = false;
    core::Vec3 OffsetM{0.0f, 0.0f, 0.0f};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    bool operator==(const BoneSocketRuntimeComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FollowLagComponent {
    f32 CatchUpRatePerSec = 10.0f;
    f32 MaxDistanceM = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FollowLagRuntimeComponent {
    using WriteByValue = void;
    using WriteKey = gameplay::GameplayWriteKey;
    using RuntimeOf = FollowLagComponent;

    core::Vec3 BehindM{0.0f, 0.0f, 0.0f};
    core::Vec3 PreviousBehindM{0.0f, 0.0f, 0.0f};
    EntityRef Followed{};
    core::WorldPosition64 FollowedPoint{};
    u32 CutSerial = 0;
    bool FollowsNothing = false;

    bool operator==(const FollowLagRuntimeComponent& Other) const noexcept {
        return BehindM == Other.BehindM && PreviousBehindM == Other.PreviousBehindM &&
            Followed.Id == Other.Followed.Id && FollowedPoint == Other.FollowedPoint && CutSerial == Other.CutSerial &&
            FollowsNothing == Other.FollowsNothing;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct TransformComponent {
    using WriteByValue = void;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};

    [[nodiscard]] core::Vec3 GetForward() const noexcept {
        return core::SafeNormalize(Rotation * core::Axis::Forward, core::Axis::Forward);
    }

    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        return core::SafeNormalize(Rotation * core::Axis::Up, core::Axis::Up);
    }

    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        return core::SafeNormalize(Rotation * core::Axis::Right, core::Axis::Right);
    }

    [[nodiscard]] core::Vec3 TransformVector(const core::Vec3& Local) const noexcept {
        return Rotation * (Local * Scale);
    }

    [[nodiscard]] core::WorldPosition64 TransformPoint(const core::Vec3& Local) const noexcept {
        return Position.Translated(TransformVector(Local));
    }

    void SetLookAt(const core::WorldPosition64& Target, const core::Vec3& WorldUp = core::Axis::Up) noexcept {
        const core::DVec3 Delta = Target.OffsetFrom(Position);
        const f64 DistanceSquared = glm::dot(Delta, Delta);
        if (DistanceSquared <= 1e-16) {
            return;
        }
        const core::DVec3 NormalizedDelta = Delta / std::sqrt(DistanceSquared);
        const core::Vec3 Forward{
            static_cast<f32>(NormalizedDelta.x),
            static_cast<f32>(NormalizedDelta.y),
            static_cast<f32>(NormalizedDelta.z),
        };
        core::Vec3 SafeUp = core::SafeNormalize(WorldUp, core::Axis::Up);
        if (std::abs(glm::dot(Forward, SafeUp)) > 0.9995f) {
            SafeUp = (std::abs(Forward.z) < 0.99f) ? core::Axis::Forward : core::Axis::Right;
        }
        const core::Vec3 Right = glm::normalize(glm::cross(Forward, SafeUp));
        const core::Vec3 Up = glm::cross(Right, Forward);
        Rotation = glm::normalize(glm::quat_cast(core::Mat3{Right, Up, -Forward}));
    }

    u32 TeleportSerial = 0;

    void MarkTeleported() noexcept {
        ++TeleportSerial;
    }

    bool operator==(const TransformComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct WorldWriteKey;

struct RuntimeSpawnedComponent {
    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GlobalTransformComponent {
    using WriteKey = WorldWriteKey;

    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    u32 TeleportSerial = 0;

    [[nodiscard]] core::Vec3 GetForward() const noexcept {
        return glm::normalize(Rotation * core::Axis::Forward);
    }
    [[nodiscard]] core::Vec3 GetUp() const noexcept {
        return glm::normalize(Rotation * core::Axis::Up);
    }
    [[nodiscard]] core::Vec3 GetRight() const noexcept {
        return glm::normalize(Rotation * core::Axis::Right);
    }

    [[nodiscard]] core::Vec3 TransformVector(const core::Vec3& Local) const noexcept {
        return Rotation * (Local * Scale);
    }

    [[nodiscard]] core::WorldPosition64 TransformPoint(const core::Vec3& Local) const noexcept {
        return Position.Translated(TransformVector(Local));
    }

    bool operator==(const GlobalTransformComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PreviousGlobalTransformRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = GlobalTransformComponent;

    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    u32 TeleportSerial = 0;
    u32 CameraCutSerial = 0;
    u64 Tick = std::numeric_limits<u64>::max();
    bool Shown = true;
    SkinningPalette SkinningMatrices;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class ShadingModelOverride : u8 {
    FromMaterial = 0,
    LitPbr = 1,
    Unlit = 2,
    Toon = 3,
};

struct MeshComponent {
    core::MeshPath MeshAssetPath;
    bool CastShadows = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct MaterialOverrideComponent {
    core::MaterialPath MaterialAssetPath;
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    ShadingModelOverride ShadingModel = ShadingModelOverride::FromMaterial;
    core::Vec4 ShaderParams{0.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class Visibility : u8 {
    Inherited = 0,
    Visible = 1,
    Hidden = 2,
};

struct VisibilityComponent {
    using WriteByValue = void;
    Visibility Value = Visibility::Inherited;

    bool operator==(const VisibilityComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GlobalVisibilityComponent {
    using WriteKey = WorldWriteKey;

    bool Visible = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

template <typename SourceType>
[[nodiscard]] bool IsShown(const SourceType& Source, EntityId Entity) {
    const auto* Global = Source.template TryGet<GlobalVisibilityComponent>(Entity);
    return Global == nullptr || Global->Visible;
}

struct EnvironmentComponent {
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    f32 SkyLuminanceNits = 28000.0f;
    core::TexturePath SkyTexturePath;
    core::Degrees SkyYawDeg{0.0f};
    f32 WindSpeedMps = 3.0f;
    core::Degrees WindYawDeg{0.0f};
    f32 WindGustStrength = 0.6f;

    [[nodiscard]] core::Vec3 GetWindDirection() const noexcept;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

inline constexpr core::Degrees CameraMinFovYDeg{5.0f};
inline constexpr core::Degrees CameraMaxFovYDeg{150.0f};

struct CameraComponent {
    bool IsActive = true;
    i32 Order = 0;
    f32 BlendInSec = 0.0f;
    u32 CutSerial = 0;

    void MarkCut() noexcept {
        ++CutSerial;
    }

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct CameraRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = CameraComponent;

    bool TakenBySequence = false;
    bool WasActiveBeforeSequence = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class ProjectionKind : u8 {
    Perspective = 0,
    Orthographic = 1,
};

struct ProjectionComponent {
    ProjectionKind Kind = ProjectionKind::Perspective;
    core::Degrees FovYDeg{55.0f};
    f32 OrthographicHeightM = 10.0f;
    f32 NearPlaneM = 0.1f;
    f32 FarPlaneM = 2000.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ExposureComponent {
    f32 Ev100 = 14.5f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DepthOfFieldComponent {
    f32 FocusDistanceM = 2.0f;
    f32 ApertureFStop = 2.0f;
    f32 SensorHeightMm = 24.0f;
    EntityRef FocusTarget{};
    f32 FocusSmoothingPerSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DepthOfFieldRuntimeComponent {
    using WriteKey = render_extract::RenderExtractWriteKey;
    using RuntimeOf = DepthOfFieldComponent;

    f32 FocusDistanceM = 0.0f;
    u32 CutSerial = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct FreeFlyCameraComponent {
    f32 MoveSpeedMps = 8.0f;
    f32 SprintMultiplier = 2.5f;
    f32 LookTurnPerPixelRad = 0.0025f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DirectionalLightComponent {
    core::Vec3 Color{1.0f, 0.97f, 0.92f};
    f32 IlluminanceLux = 100000.0f;
    f32 ShadowMaxDistanceM = 85.0f;
    f32 ShadowNormalBiasM = 0.025f;
    u32 ShadowCascadeCount = 4;
    f32 ContactShadowLengthM = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DirectionalLightRuntimeComponent {
    using WriteKey = runtime::RuntimeWriteKey;
    using RuntimeOf = DirectionalLightComponent;

    bool ColorKeyed = false;
    core::Vec3 Color{0.0f, 0.0f, 0.0f};
    bool RotationKeyed = false;
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct PointLightComponent {
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 IntensityLm = 1000.0f;
    f32 RangeM = 8.0f;
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;
    EntityRef SourceMesh{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct RectLightComponent {
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 IntensityLm = 1000.0f;
    core::Vec2 SizeM{1.0f, 1.0f};
    bool TwoSided = false;
    f32 RangeM = 8.0f;
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;
    EntityRef SourceMesh{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct SpotLightComponent {
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 IntensityLm = 1000.0f;
    f32 RangeM = 12.0f;
    core::Degrees InnerConeDeg{18.0f};
    core::Degrees OuterConeDeg{26.0f};
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;
    bool ToonKeyLight = false;
    core::TexturePath CookieTexturePath;
    core::LightProfilePath IesProfilePath;
    EntityRef SourceMesh{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct LightFlickerComponent {
    f32 BrightnessSwingRatio = 0.3f;
    f32 SpeedHz = 4.0f;
    f32 SwayM = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct DecalComponent {
    core::TexturePath BaseColorTexturePath;
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 Opacity = 1.0f;
    f32 Roughness = 0.5f;
    f32 RoughnessBlend = 0.0f;
    f32 WetnessRatio = 0.0f;
    core::Vec3 SizeM{1.0f, 1.0f, 0.5f};
    core::Degrees FadeStartAngleDeg{60.0f};
    core::Degrees FadeEndAngleDeg{80.0f};
    i32 SortOrder = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ReflectionProbeComponent {
    core::Vec3 HalfExtentsM{5.0f, 3.0f, 5.0f};
    f32 BlendDistanceM = 1.0f;
    u32 RecaptureSerial = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct GiVolumeComponent {
    core::Vec3 HalfExtentsM{5.0f, 2.0f, 5.0f};
    f32 ProbeSpacingM = 1.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::world
