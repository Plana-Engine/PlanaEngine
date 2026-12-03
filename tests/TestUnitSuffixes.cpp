#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <type_traits>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/games/vehicle_sandbox/VehicleSandboxModule.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/InputActionMap.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

// AGENTS.md rule `unit-suffix`: every reflected floating-point or vector field names its unit at the end of its
// name (`ArmLengthM`, `BlendDurationSec`, `MaxSteerAngleDeg`), or ends in a word that is unitless by definition
// (`Scale`, `Ratio`, `Weight`, ...). Agents and files only see the name, so the name is where the unit has to be.

namespace {

// Units, in the one spelling allowed for new fields (`Sec`, not `Seconds`; `Deg`, not `Degrees`).
constexpr std::array<std::string_view, 26> UnitSuffixes{
    "M",  "Mm",  "Kg", "Sec",   "Ms",  "Deg", "Rad",  "Mps",    "Mps2",   "Kmh",   "Hz",     "Nm",   "N",
    "Ns", "Rpm", "Ev", "Ev100", "Lux", "Lm",  "Nits", "Pixels", "Frames", "Ticks", "PerSec", "PerM", "PerMps",
};

// Words that are unitless by definition.
constexpr std::array<std::string_view, 27> UnitlessSuffixes{
    "Scale",     "Ratio",    "Strength",   "Factor",   "Multiplier", "Coeff",       "Weight",   "Fraction", "Blend",
    "Alpha",     "Exponent", "Saturation", "Tint",     "Color",      "Opacity",     "Albedo",   "Phase",    "Input",
    "Direction", "Axis",     "Normal",     "Contrast", "Friction",   "Restitution", "Deadzone", "Pivot",    "Split",
};

// Fields named before this rule. Rename one (and the keys in content files) when you next change it, then delete
// its line here; never add a line. Long unit spellings (`Seconds`, `Degrees`) are listed too.
constexpr auto LegacyFieldsWithoutUnit = std::to_array<std::string_view>({
    "ToonLookParams.RampDefault.ShadowThreshold",
    "ToonLookParams.RampDefault.ShadowSoftness",
    "ToonLookParams.RampDefault.DeepShadowThreshold",
    "ToonLookParams.RampDefault.DeepShadowSoftness",
    "ToonLookParams.RampSkin.ShadowThreshold",
    "ToonLookParams.RampSkin.ShadowSoftness",
    "ToonLookParams.RampSkin.DeepShadowThreshold",
    "ToonLookParams.RampSkin.DeepShadowSoftness",
    "ToonLookParams.RampHair.ShadowThreshold",
    "ToonLookParams.RampHair.ShadowSoftness",
    "ToonLookParams.RampHair.DeepShadowThreshold",
    "ToonLookParams.RampHair.DeepShadowSoftness",
    "ToonLookParams.Shading.IblFlatten",
    "ToonLookParams.Shading.MinShadowLight",
    "ToonLookParams.Shading.LightMax",
    "ToonLookParams.Shading.RimLightFacing",
    "ToonLookParams.Shading.IndirectCameraPull",
    "ToonLookParams.Shading.IndirectHeadSpherical",
    "ToonLookParams.Shading.FaceSdfSoftness",
    "ToonLookParams.Shading.HairSpecularShift",
    "ToonLookParams.Shading.HairSecondaryShift",
    "ToonLookParams.Shading.EyeParallaxDepth",
    "ToonLookParams.Shading.OutlineDepthBias",
    "PostProcessLookParams.BloomThreshold",
    "PostProcessLookParams.BloomSoftKnee",
    "PostProcessLookParams.BloomIntensity",
    "PostProcessLookParams.BloomScatter",
    "PostProcessLookParams.AoFalloffRange",
    "PostProcessLookParams.AoPower",
    "EnvironmentLookParams.FogDensity",
    "EnvironmentLookParams.HeightFogDensity",
    "EnvironmentLookParams.HeightFogBaseY",
    "EnvironmentLookParams.HeightFogFalloff",
    "EnvironmentLookParams.Anisotropy",
    "EnvironmentLookParams.AmbientRadiance",
    "CameraTuningParams.PivotOffset",
    "CameraTuningParams.ShoulderOffset",
    "CameraTuningParams.CollisionPullInRate",
    "CameraTuningParams.CollisionRecoverRate",
    "CameraTuningParams.LookSensitivityDegPerUnit",
    "CameraTuningParams.FovBlendRate",
    "GamepadCurveSettings.GamepadLookSensitivity",
    "Transform.LocalOffset",
    "Camera.FovYDegrees",
    "Camera.NearPlane",
    "Camera.FarPlane",
    "Camera.ApertureFStop",
    "Camera.FocusSmoothingSpeed",
    "DirectionalLight.ShadowMaxDistance",
    "DirectionalLight.ShadowNormalBias",
    "KinematicMotion.LinearVelocity",
    "Timeline.AudioOffsetSeconds",
    "Timeline.SeekRequestSeconds",
    "Timeline.TimeSeconds",
    "Timeline.DurationSeconds",
    "Timeline.AnchorTimeSeconds",
    "EngineTuning.CameraMoveSpeed",
    "EngineTuning.CameraLookSensitivity",
    "EngineTuning.AmbientIntensity",
    "EngineTuning.ExposureAdaptationSpeed",
    "EngineTuning.MeshLodBias",
    "SurfaceMaterialParams.RollingResistance",
    "VehicleTuningParams.ChassisHalfExtents",
    "VehicleTuningParams.ChassisShapeLocalOffset",
    "VehicleTuningParams.CenterOfMassOffset",
    "VehicleTuningParams.LinearDamping",
    "VehicleTuningParams.AngularDamping",
    "VehicleTuningParams.EngineInertia",
    "VehicleTuningParams.EngineDamping",
    "VehicleTuningParams.WheelBaseHalfZ",
    "VehicleTuningParams.TrackHalfWidthX",
    "VehicleTuningParams.WheelMountHeightY",
    "VehicleTuningParams.FrontSpringDamping",
    "VehicleTuningParams.RearSpringDamping",
    "VehicleTuningParams.FrontAntiRollStiffness",
    "VehicleTuningParams.RearAntiRollStiffness",
    "VehicleTuningParams.FrontLongitudinalGrip",
    "VehicleTuningParams.RearLongitudinalGrip",
    "VehicleTuningParams.FrontLateralGrip",
    "VehicleTuningParams.RearLateralGrip",
    "RigidBody.LinearDamping",
    "RigidBody.AngularDamping",
    "RigidBody.LinearVelocity",
    "Collider.HalfExtents",
    "Collider.Radius",
    "Collider.HalfHeight",
    "Collider.LocalOffset",
    "Collider.FrictionOverride",
    "Collider.RestitutionOverride",
    "CharacterController.Velocity",
    "RagdollTuningParams.LinearDamping",
    "RagdollTuningParams.AngularDamping",
    "Animator.PlaybackSpeed",
    "Animator.CurrentTimeSeconds",
    "Animator.LocalMoveVelocity",
    "Animator.StateBlendDuration",
    "Animator.UpperBodyTimeSeconds",
    "Animator.ExternalTimeSeconds",
    "FootPlacement.PelvisInterpSpeed",
    "FootPlacement.StrideWeightDrop",
    "FootPlacement.BlendOutSpeed",
    "FootPlacement.LeftFootTargetModel",
    "FootPlacement.RightFootTargetModel",
    "FootPlacement.LeftFootNormalModel",
    "FootPlacement.RightFootNormalModel",
    "HandIk.LeftTargetModel",
    "HandIk.RightTargetModel",
    "HandIk.LeftPoleModel",
    "HandIk.RightPoleModel",
    "Expression.Happy",
    "Expression.Angry",
    "Expression.Sad",
    "Expression.Relaxed",
    "Expression.Surprised",
    "Expression.Blink",
    "Expression.Aa",
    "Expression.Ih",
    "Expression.Ou",
    "Expression.Ee",
    "Expression.Oh",
    "SocketAttachment.LocalOffset",
    "AnimRuntime.StateTransitionElapsed",
    "AnimRuntime.StateLocalTimeSeconds",
    "AnimRuntime.AccumulatedThrottleDt",
    "VehicleGameplayTuningParams.ArcadeTurnAssist",
    "VehicleGameplayTuningParams.ArcadeLateralGripDamping",
    "VehicleGameplayTuningParams.YawStabilityDamping",
    "VehicleGameplayTuningParams.DriverSeatLocalOffset",
    "VehicleGameplayTuningParams.LeftExitLocalOffset",
    "VehicleGameplayTuningParams.RightExitLocalOffset",
    "VehicleGameplayTuningParams.TopExitLocalOffset",
    "VehicleGameplayTuningParams.SteeringWheelLocalCenter",
});

// "MaxSteerAngleDeg" -> {"Max", "Steer", "Angle", "Deg"}; digits stay on their word ("Mps2", "Ev100").
std::vector<std::string> SplitWords(std::string_view Name) {
    const plana::usize Dot = Name.rfind('.');
    if (Dot != std::string_view::npos) {
        Name = Name.substr(Dot + 1u);
    }
    std::vector<std::string> Words;
    for (const char C : Name) {
        if ((C >= 'A' && C <= 'Z') || Words.empty()) {
            Words.emplace_back();
        }
        Words.back().push_back(C);
    }
    return Words;
}

bool EndsWithKnownSuffix(std::string_view CppName) {
    const std::vector<std::string> Words = SplitWords(CppName);
    for (plana::usize Count = 1u; Count <= 3u && Count <= Words.size(); ++Count) {
        std::string Suffix;
        for (plana::usize Index = Words.size() - Count; Index < Words.size(); ++Index) {
            Suffix += Words[Index];
        }
        for (const std::string_view Known : UnitSuffixes) {
            if (Suffix == Known) {
                return true;
            }
        }
        for (const std::string_view Known : UnitlessSuffixes) {
            if (Suffix == Known) {
                return true;
            }
        }
    }
    return false;
}

bool IsMeasuredKind(plana::core::FieldKind Kind) {
    using plana::core::FieldKind;
    return Kind == FieldKind::Float32 || Kind == FieldKind::Float64 || Kind == FieldKind::Vec2 ||
        Kind == FieldKind::Vec3 || Kind == FieldKind::Vec4;
}

}  // namespace

TEST_CASE("Every reflected measurement names its unit", "[core][reflection][guardrails]") {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::vehicle_sandbox::VehicleSandboxModule VehicleModule;
    runtime::RuntimeConfig Cfg{};
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Disabled;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.GameModule = &VehicleModule;
#if defined(PLANA_TEST_CONTENT_DIR)
    Cfg.ContentRootDir = PLANA_TEST_CONTENT_DIR;
#endif
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Cfg));

    std::vector<const core::TypeDescriptor*> Types = Engine.GetWorld().GetRegisteredComponents();
    for (const world::TuningDomainEntry& Domain : Engine.GetTuningRegistry().GetEntries()) {
        if (Domain.ProfileTypeDescriptor != nullptr) {
            Types.push_back(Domain.ProfileTypeDescriptor);
        }
    }
    Types.push_back(&physics::SurfaceMaterialParams::DescribeType());
    Types.push_back(&platform::GamepadCurveSettings::DescribeType());

    std::set<std::string, std::less<>> Seen;
    std::ostringstream Missing;
    std::set<std::string, std::less<>> LegacySeen;
    for (const core::TypeDescriptor* Type : Types) {
        REQUIRE(Type != nullptr);
        if (!Seen.insert(Type->Name).second) {
            continue;
        }
        for (const core::FieldDescriptor& Field : Type->Fields) {
            if (!IsMeasuredKind(Field.Kind) || EndsWithKnownSuffix(Field.CppName)) {
                continue;
            }
            const std::string FullName = Type->Name + "." + Field.CppName;
            if (std::ranges::find(LegacyFieldsWithoutUnit, FullName) != LegacyFieldsWithoutUnit.end()) {
                LegacySeen.insert(FullName);
            } else {
                Missing << "\n  " << FullName;
            }
        }
    }
    std::ostringstream Stale;
    for (const std::string_view Legacy : LegacyFieldsWithoutUnit) {
        if (!LegacySeen.contains(Legacy)) {
            Stale << "\n  " << Legacy;
        }
    }

    INFO(
        "Name the unit at the end of each field (AGENTS.md rule `unit-suffix`; allowed: M, Kg, Sec, Deg, Rad, Mps, "
        "Kmh, Hz, ... or a unitless word such as Scale/Ratio/Weight, see TestUnitSuffixes.cpp):"
        << Missing.str()
    );
    CHECK(Missing.str().empty());
    INFO(
        "These legacy entries now have a unit (or no longer exist); delete their lines from "
        "LegacyFieldsWithoutUnit:"
        << Stale.str()
    );
    CHECK(Stale.str().empty());

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("Angle types convert only through ToRadians / ToDegrees", "[core][units]") {
    using plana::core::Degrees;
    using plana::core::Radians;
    static_assert(!std::is_convertible_v<plana::f32, Degrees>);
    static_assert(!std::is_convertible_v<Degrees, plana::f32>);
    static_assert(!std::is_convertible_v<Degrees, Radians>);
    static_assert(!std::is_convertible_v<Radians, Degrees>);

    CHECK(plana::core::ToRadians(Degrees{180.0f}).Value == Catch::Approx(3.14159265f));
    CHECK(plana::core::ToDegrees(Radians{3.14159265f}).Value == Catch::Approx(180.0f));
    // Same arithmetic as glm::radians, so replacing one with the other keeps results bit-identical.
    CHECK(plana::core::ToRadians(Degrees{37.5f}).Value == glm::radians(37.5f));
    CHECK(plana::core::Lerp(Degrees{10.0f}, Degrees{30.0f}, 0.25f).Value == glm::mix(10.0f, 30.0f, 0.25f));
    CHECK(std::clamp(Degrees{200.0f}, Degrees{-90.0f}, Degrees{90.0f}) == Degrees{90.0f});
}
