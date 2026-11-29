#include "plana/runtime/CameraRigSystem.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

[[nodiscard]] f32 WrapSignedDegrees(f32 Degrees) noexcept {
    f32 Wrapped = std::fmod(Degrees + 180.0f, 360.0f);
    if (Wrapped < 0.0f) {
        Wrapped += 360.0f;
    }
    return Wrapped - 180.0f;
}

}  // namespace

const core::TypeDescriptor& CameraTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraTuningParams>(
            "CameraTuningParams",
            "Declarative 3rd-person spring-arm camera rig & speed-FOV tuning.")
            .Field("OnFootArmLengthM", "OnFootArmLengthM", &CameraTuningParams::OnFootArmLengthM)
            .Field("OnFootPivotOffset", "OnFootPivotOffset", &CameraTuningParams::OnFootPivotOffset)
            .Field("OnFootShoulderOffset", "OnFootShoulderOffset",
                   &CameraTuningParams::OnFootShoulderOffset)
            .Field("VehicleArmLengthM", "VehicleArmLengthM", &CameraTuningParams::VehicleArmLengthM)
            .Field("VehiclePivotOffset", "VehiclePivotOffset",
                   &CameraTuningParams::VehiclePivotOffset)
            .Field("VehicleLookAheadPerMps", "VehicleLookAheadPerMps",
                   &CameraTuningParams::VehicleLookAheadPerMps)
            .Field("ProbeSphereRadiusM", "ProbeSphereRadiusM",
                   &CameraTuningParams::ProbeSphereRadiusM)
            .Field("MinWallClearanceDistM", "MinWallClearanceDistM",
                   &CameraTuningParams::MinWallClearanceDistM)
            .Field("CollisionPullInRate", "CollisionPullInRate",
                   &CameraTuningParams::CollisionPullInRate)
            .Field("CollisionRecoverRate", "CollisionRecoverRate",
                   &CameraTuningParams::CollisionRecoverRate)
            .Field("PitchMinDeg", "PitchMinDeg", &CameraTuningParams::PitchMinDeg)
            .Field("PitchMaxDeg", "PitchMaxDeg", &CameraTuningParams::PitchMaxDeg)
            .Field("LookSensitivityDegPerUnit", "LookSensitivityDegPerUnit",
                   &CameraTuningParams::LookSensitivityDegPerUnit)
            .Field("VehicleAutoAlignStrength", "VehicleAutoAlignStrength",
                   &CameraTuningParams::VehicleAutoAlignStrength)
            .Field("VehicleAutoAlignMinSpeedKmh", "VehicleAutoAlignMinSpeedKmh",
                   &CameraTuningParams::VehicleAutoAlignMinSpeedKmh)
            .Field("ManualLookCooldownSec", "ManualLookCooldownSec",
                   &CameraTuningParams::ManualLookCooldownSec)
            .Field("BaseFovDeg", "BaseFovDeg", &CameraTuningParams::BaseFovDeg)
            .Field("MaxSpeedFovDeg", "MaxSpeedFovDeg", &CameraTuningParams::MaxSpeedFovDeg)
            .Field("FovReferenceSpeedKmh", "FovReferenceSpeedKmh",
                   &CameraTuningParams::FovReferenceSpeedKmh)
            .Field("FovBlendRate", "FovBlendRate", &CameraTuningParams::FovBlendRate)
            .Field("EnterExitBlendDurationSec", "EnterExitBlendDurationSec",
                   &CameraTuningParams::EnterExitBlendDurationSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ThirdPersonCameraComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraComponent>(
            "ThirdPersonCamera", "3rd-person spring-arm orbit & vehicle chase camera controller.")
            .Field("enabled", "Enabled", &ThirdPersonCameraComponent::Enabled)
            .Field("target_entity_name", "TargetEntityName",
                   &ThirdPersonCameraComponent::TargetEntityName)
            .Field("tuning_profile", "TuningProfile", &ThirdPersonCameraComponent::TuningProfile)
            .Field("orbit_yaw_deg", "OrbitYawDeg", &ThirdPersonCameraComponent::OrbitYawDeg)
            .Field("orbit_pitch_deg", "OrbitPitchDeg", &ThirdPersonCameraComponent::OrbitPitchDeg)
            .Field("current_arm_length_m", "CurrentArmLengthM",
                   &ThirdPersonCameraComponent::CurrentArmLengthM, TelemetryFlags)
            .Field("current_vehicle_blend", "CurrentVehicleBlend",
                   &ThirdPersonCameraComponent::CurrentVehicleBlend, TelemetryFlags)
            .Field("wall_occluded", "WallOccluded", &ThirdPersonCameraComponent::WallOccluded,
                   TelemetryFlags)
            .Build();
    return Descriptor;
}

CameraTuningStore::CameraTuningStore() {
    ResetDefaults();
}

void CameraTuningStore::ResetDefaults() {
    DefaultProfileName = "default";
    Profiles.clear();
    FallbackProfile = CameraTuningParams{};
    Profiles.emplace("default", FallbackProfile);
    ++Revision;
}

const CameraTuningParams& CameraTuningStore::GetProfile(std::string_view ProfileName) const {
    if (!ProfileName.empty()) {
        const auto Found = Profiles.find(std::string(ProfileName));
        if (Found != Profiles.end()) {
            return Found->second;
        }
    }
    const auto DefIt = Profiles.find(DefaultProfileName);
    if (DefIt != Profiles.end()) {
        return DefIt->second;
    }
    return FallbackProfile;
}

bool CameraTuningStore::HasProfile(std::string_view ProfileName) const {
    return Profiles.find(std::string(ProfileName)) != Profiles.end();
}

void CameraTuningStore::SetProfile(std::string ProfileName, const CameraTuningParams& Params) {
    Profiles[std::move(ProfileName)] = Params;
    ++Revision;
}

nlohmann::json CameraTuningStore::ToJson() const {
    std::vector<std::string> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames);

    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const std::string& Name : SortedNames) {
        ProfilesJson[Name] = CameraTuningParams::DescribeType().SerializeToJson(&Profiles.at(Name));
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

bool CameraTuningStore::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "camera_tuning root must be a JSON object";
        return false;
    }
    CameraTuningStore Staged = *this;
    Staged.Profiles.clear();
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    if (Staged.Profiles.empty()) {
        OutError = "camera_tuning must contain at least one profile";
        return false;
    }
    *this = std::move(Staged);
    ++Revision;
    return true;
}

bool CameraTuningStore::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "camera_tuning patch must be a JSON object";
        return false;
    }

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;

    const bool HasEnvelope = PatchJson.contains("profiles") ||
                             PatchJson.contains("default_profile") ||
                             PatchJson.contains("schema_version");

    const auto ValidateParams = [&](const CameraTuningParams& P) -> bool {
        if (P.OnFootArmLengthM < 0.3f || P.VehicleArmLengthM < 0.5f ||
            P.ProbeSphereRadiusM < 0.02f || P.PitchMaxDeg <= P.PitchMinDeg ||
            P.BaseFovDeg < 15.0f || P.MaxSpeedFovDeg > 140.0f) {
            OutError = "camera_tuning constraints violated";
            return false;
        }
        return true;
    };

    if (HasEnvelope) {
        for (const auto& [Key, Val] : PatchJson.items()) {
            if (Key == "schema_version") {
                if (!Val.is_number_integer() || Val.get<i32>() != 1) {
                    OutError = "unsupported camera_tuning schema_version";
                    return false;
                }
            } else if (Key == "default_profile") {
                if (!Val.is_string() || Val.get_ref<const std::string&>().empty()) {
                    OutError = "default_profile must be a non-empty string";
                    return false;
                }
                NextDefault = Val.get<std::string>();
            } else if (Key == "profiles") {
                if (!Val.is_object()) {
                    OutError = "'profiles' must be a JSON object";
                    return false;
                }
                for (const auto& [ProfName, ProfPatch] : Val.items()) {
                    CameraTuningParams Base = FallbackProfile;
                    if (const auto Existing = NextProfiles.find(ProfName);
                        Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!CameraTuningParams::DescribeType().PatchFromJson(&Base, ProfPatch,
                                                                          OutError) ||
                        !ValidateParams(Base)) {
                        return false;
                    }
                    NextProfiles[ProfName] = Base;
                }
            } else {
                OutError = std::format("unknown camera_tuning key '{}'", Key);
                return false;
            }
        }
    } else {
        CameraTuningParams Base = GetProfile(NextDefault);
        if (!CameraTuningParams::DescribeType().PatchFromJson(&Base, PatchJson, OutError) ||
            !ValidateParams(Base)) {
            return false;
        }
        NextProfiles[NextDefault] = Base;
    }

    DefaultProfileName = std::move(NextDefault);
    Profiles = std::move(NextProfiles);
    if (const auto DefIt = Profiles.find(DefaultProfileName); DefIt != Profiles.end()) {
        FallbackProfile = DefIt->second;
    }
    ++Revision;
    return true;
}

bool CameraTuningStore::LoadFromFile(const platform::VirtualFileSystem& Vfs,
                                     std::string_view LogicalOrPhysicalPath,
                                     std::string& OutError) {
    std::string RawText;
    if (!Vfs.ReadText(LogicalOrPhysicalPath, RawText)) {
        OutError = std::format("failed reading '{}'", LogicalOrPhysicalPath);
        return false;
    }
    nlohmann::json Parsed;
    try {
        Parsed = nlohmann::json::parse(RawText);
    } catch (const std::exception& Ex) {
        OutError = std::format("JSON parse error in '{}': {}", LogicalOrPhysicalPath, Ex.what());
        return false;
    }
    return LoadFromJson(Parsed, OutError);
}

bool CameraTuningStore::SaveToFile(platform::VirtualFileSystem& Vfs,
                                   std::string_view LogicalOrPhysicalPath,
                                   std::string& OutError) const {
    const std::string Dump = ToJson().dump(2) + "\n";
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dump)) {
        OutError = std::format("failed writing '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

nlohmann::json CameraTuningStore::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
}

void CameraRigSystem::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ThirdPersonCameraComponent>();
}

bool CameraRigSystem::Step(world::World& TargetWorld, const physics::PhysicsWorld& PhysWorld,
                           const core::Vec2& LookDelta, f32 DeltaSeconds) {
    PLANA_PROFILE_SCOPE("CameraRigSystem::Step");
    const f32 SafeDt = std::max(0.0f, DeltaSeconds);
    u32 ActiveCount = 0;

    TargetWorld.EachDeterministic<world::TransformComponent, world::CameraComponent,
                                  ThirdPersonCameraComponent>(
        [&](world::EntityId /*CamEntity*/, world::TransformComponent& CamTrans,
            world::CameraComponent& Cam, ThirdPersonCameraComponent& Rig) {
            if (!Rig.Enabled) {
                return;
            }
            if (!Rig.TargetEntity.IsValid() || !TargetWorld.IsAlive(Rig.TargetEntity)) {
                Rig.TargetEntity = world::EntityId{};
                if (!Rig.TargetEntityName.empty()) {
                    Rig.TargetEntity = TargetWorld.FindEntityByName(Rig.TargetEntityName);
                }
            }
            if (!Rig.TargetEntity.IsValid()) {
                return;
            }
            const auto* TargetTrans =
                TargetWorld.TryGet<world::TransformComponent>(Rig.TargetEntity);
            if (TargetTrans == nullptr) {
                return;
            }

            ++ActiveCount;
            const CameraTuningParams& Params = Tuning.GetProfile(Rig.TuningProfile);

            // Apply player orbit look delta (RH +Y up, +Z forward at Yaw=0, screen-right = -X).
            if (glm::dot(LookDelta, LookDelta) > 1e-6f) {
                Rig.OrbitYawDeg = WrapSignedDegrees(Rig.OrbitYawDeg -
                                                    LookDelta.x * Params.LookSensitivityDegPerUnit);
                Rig.OrbitPitchDeg =
                    std::clamp(Rig.OrbitPitchDeg + LookDelta.y * Params.LookSensitivityDegPerUnit,
                               Params.PitchMinDeg, Params.PitchMaxDeg);
                Rig.ManualLookCooldownSec = Params.ManualLookCooldownSec;
            } else {
                Rig.ManualLookCooldownSec = std::max(0.0f, Rig.ManualLookCooldownSec - SafeDt);
            }

            auto* CharCtrl =
                TargetWorld.TryGet<physics::CharacterControllerComponent>(Rig.TargetEntity);
            const auto* DirectVehicle =
                TargetWorld.TryGet<physics::VehicleComponent>(Rig.TargetEntity);

            world::EntityId ActiveVehicleEntity{};
            const physics::VehicleComponent* ActiveVehicle = nullptr;
            const world::TransformComponent* ActiveVehicleTrans = nullptr;

            if (CharCtrl != nullptr && CharCtrl->IsInVehicle() &&
                TargetWorld.IsAlive(CharCtrl->OccupiedVehicle)) {
                ActiveVehicleEntity = CharCtrl->OccupiedVehicle;
                ActiveVehicle = TargetWorld.TryGet<physics::VehicleComponent>(ActiveVehicleEntity);
                ActiveVehicleTrans =
                    TargetWorld.TryGet<world::TransformComponent>(ActiveVehicleEntity);
            } else if (DirectVehicle != nullptr && DirectVehicle->Enabled) {
                ActiveVehicleEntity = Rig.TargetEntity;
                ActiveVehicle = DirectVehicle;
                ActiveVehicleTrans = TargetTrans;
            }

            const bool InVehicleMode = (ActiveVehicle != nullptr && ActiveVehicleTrans != nullptr);
            const f32 BlendRate = 1.0f / std::max(0.01f, Params.EnterExitBlendDurationSec);
            if (InVehicleMode) {
                Rig.CurrentVehicleBlend =
                    std::min(1.0f, Rig.CurrentVehicleBlend + BlendRate * SafeDt);
            } else {
                Rig.CurrentVehicleBlend =
                    std::max(0.0f, Rig.CurrentVehicleBlend - BlendRate * SafeDt);
            }

            // Auto-align chase yaw behind moving vehicle after manual-look cooldown.
            f32 VehicleSpeedKmh = 0.0f;
            core::Vec3 VehicleVel{0.0f, 0.0f, 0.0f};
            if (InVehicleMode) {
                VehicleSpeedKmh = ActiveVehicle->SpeedKmh;
                if (const auto* VehRb =
                        TargetWorld.TryGet<physics::RigidBodyComponent>(ActiveVehicleEntity)) {
                    VehicleVel = VehRb->LinearVelocity;
                }
                if (Rig.ManualLookCooldownSec <= 0.0f &&
                    ActiveVehicle->ForwardSpeedMps * 3.6f >= Params.VehicleAutoAlignMinSpeedKmh) {
                    const core::Vec3 VehHeading =
                        ActiveVehicleTrans->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                    const f32 DesiredYawDeg = glm::degrees(std::atan2(VehHeading.x, VehHeading.z));
                    const f32 DeltaYaw = WrapSignedDegrees(DesiredYawDeg - Rig.OrbitYawDeg);
                    const f32 AlignAlpha =
                        1.0f - std::exp(-Params.VehicleAutoAlignStrength * SafeDt);
                    Rig.OrbitYawDeg = WrapSignedDegrees(Rig.OrbitYawDeg + DeltaYaw * AlignAlpha);
                }
            }

            const f32 YawRad = glm::radians(Rig.OrbitYawDeg);
            const f32 PitchRad = glm::radians(Rig.OrbitPitchDeg);
            if (CharCtrl != nullptr) {
                CharCtrl->ReferenceYawRad = YawRad;
            }

            const core::Vec3 RightHoriz{-std::cos(YawRad), 0.0f, std::sin(YawRad)};
            const core::Vec3 FootOffset = Params.OnFootPivotOffset +
                                          RightHoriz * Params.OnFootShoulderOffset.x +
                                          core::Vec3{0.0f, Params.OnFootShoulderOffset.y, 0.0f};
            const core::WorldPos64 FootPivot = TargetTrans->Position.Translated(FootOffset);

            core::WorldPos64 PivotWorld = FootPivot;
            if (InVehicleMode) {
                const core::Vec3 LookAhead = VehicleVel * Params.VehicleLookAheadPerMps;
                const core::WorldPos64 VehPivot =
                    ActiveVehicleTrans->Position.Translated(Params.VehiclePivotOffset + LookAhead);
                PivotWorld = FootPivot.Translated(VehPivot.OffsetFrom(FootPivot) *
                                                  static_cast<f64>(Rig.CurrentVehicleBlend));
            }

            const core::Vec3 LookDir = glm::normalize(core::Vec3{
                std::sin(YawRad) * std::cos(PitchRad),
                -std::sin(PitchRad),
                std::cos(YawRad) * std::cos(PitchRad),
            });

            const f32 DesiredArmM = glm::mix(Params.OnFootArmLengthM, Params.VehicleArmLengthM,
                                             Rig.CurrentVehicleBlend);
            f32 AllowedArmM = DesiredArmM;
            Rig.WallOccluded = false;

            if (PhysWorld.IsInitialized()) {
                physics::SphereSweepQuery Probe{};
                Probe.Start = PivotWorld;
                Probe.End = PivotWorld.Translated(-LookDir * DesiredArmM);
                Probe.Radius = Params.ProbeSphereRadiusM;
                Probe.LayerMask = physics::LayerBit(physics::PhysicsLayer::StaticWorld) |
                                  physics::LayerBit(physics::PhysicsLayer::VehicleChassis);
                Probe.IgnoreEntity1 = Rig.TargetEntity;
                Probe.IgnoreEntity2 = ActiveVehicleEntity;

                const physics::SweepHit Hit = PhysWorld.SweepSphereClosest(Probe);
                if (Hit.Hit) {
                    Rig.WallOccluded = true;
                    AllowedArmM = std::max(Params.MinWallClearanceDistM,
                                           static_cast<f32>(Hit.Fraction) * DesiredArmM - 0.04f);
                }
            }

            if (AllowedArmM < Rig.CurrentArmLengthM) {
                // Clamp immediately on wall impact so camera never clips inside geometry.
                Rig.CurrentArmLengthM = AllowedArmM;
            } else {
                const f32 RecoverAlpha = 1.0f - std::exp(-Params.CollisionRecoverRate * SafeDt);
                Rig.CurrentArmLengthM = glm::mix(Rig.CurrentArmLengthM, AllowedArmM, RecoverAlpha);
            }

            const f32 SpeedRatio =
                InVehicleMode
                    ? std::clamp(VehicleSpeedKmh / std::max(1.0f, Params.FovReferenceSpeedKmh),
                                 0.0f, 1.0f)
                    : 0.0f;
            const f32 TargetFovDeg = glm::mix(Params.BaseFovDeg, Params.MaxSpeedFovDeg, SpeedRatio);
            const f32 FovAlpha =
                (SafeDt > 0.0f) ? (1.0f - std::exp(-Params.FovBlendRate * SafeDt)) : 1.0f;
            Cam.FovYDegrees = glm::mix(Cam.FovYDegrees, TargetFovDeg, FovAlpha);

            CamTrans.Position = PivotWorld.Translated(-LookDir * Rig.CurrentArmLengthM);
            CamTrans.SetLookAt(PivotWorld);
        });

    LastActiveRigCount = ActiveCount;
    return ActiveCount > 0;
}

nlohmann::json CameraRigSystem::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::runtime::CameraRigSystem"},
        {"active_rigs", LastActiveRigCount},
        {"tuning", Tuning.Inspect()},
    };
}

}  // namespace plana::runtime
