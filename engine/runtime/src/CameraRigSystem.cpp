#include "plana/runtime/CameraRigSystem.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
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

[[nodiscard]] CameraTuningParams BlendCameraParams(
    const CameraTuningParams& From,
    const CameraTuningParams& To,
    f32 Alpha
) noexcept {
    const f32 T = std::clamp(Alpha, 0.0f, 1.0f);
    CameraTuningParams Out = To;
    Out.ArmLengthM = glm::mix(From.ArmLengthM, To.ArmLengthM, T);
    Out.PivotOffset = glm::mix(From.PivotOffset, To.PivotOffset, T);
    Out.ShoulderOffset = glm::mix(From.ShoulderOffset, To.ShoulderOffset, T);
    Out.LookAheadPerMps = glm::mix(From.LookAheadPerMps, To.LookAheadPerMps, T);
    Out.AutoAlignStrength = glm::mix(From.AutoAlignStrength, To.AutoAlignStrength, T);
    Out.AutoAlignMinSpeedKmh = glm::mix(From.AutoAlignMinSpeedKmh, To.AutoAlignMinSpeedKmh, T);
    Out.BaseFovDeg = glm::mix(From.BaseFovDeg, To.BaseFovDeg, T);
    Out.MaxSpeedFovDeg = glm::mix(From.MaxSpeedFovDeg, To.MaxSpeedFovDeg, T);
    Out.FovReferenceSpeedKmh = glm::mix(From.FovReferenceSpeedKmh, To.FovReferenceSpeedKmh, T);
    return Out;
}

}  // namespace

const core::TypeDescriptor& CameraTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CameraTuningParams>(
            "CameraTuningParams",
            "Declarative 3rd-person spring-arm camera rig & speed-FOV profile."
        )
            .Field("ArmLengthM", "ArmLengthM", &CameraTuningParams::ArmLengthM)
            .Field("PivotOffset", "PivotOffset", &CameraTuningParams::PivotOffset)
            .Field("ShoulderOffset", "ShoulderOffset", &CameraTuningParams::ShoulderOffset)
            .Field("LookAheadPerMps", "LookAheadPerMps", &CameraTuningParams::LookAheadPerMps)
            .Field("ProbeSphereRadiusM", "ProbeSphereRadiusM", &CameraTuningParams::ProbeSphereRadiusM)
            .Field("MinWallClearanceDistM", "MinWallClearanceDistM", &CameraTuningParams::MinWallClearanceDistM)
            .Field("CollisionPullInRate", "CollisionPullInRate", &CameraTuningParams::CollisionPullInRate)
            .Field("CollisionRecoverRate", "CollisionRecoverRate", &CameraTuningParams::CollisionRecoverRate)
            .Field("PitchMinDeg", "PitchMinDeg", &CameraTuningParams::PitchMinDeg)
            .Field("PitchMaxDeg", "PitchMaxDeg", &CameraTuningParams::PitchMaxDeg)
            .Field(
                "LookSensitivityDegPerUnit",
                "LookSensitivityDegPerUnit",
                &CameraTuningParams::LookSensitivityDegPerUnit
            )
            .Field("AutoAlignStrength", "AutoAlignStrength", &CameraTuningParams::AutoAlignStrength)
            .Field("AutoAlignMinSpeedKmh", "AutoAlignMinSpeedKmh", &CameraTuningParams::AutoAlignMinSpeedKmh)
            .Field("ManualLookCooldownSec", "ManualLookCooldownSec", &CameraTuningParams::ManualLookCooldownSec)
            .Field("BaseFovDeg", "BaseFovDeg", &CameraTuningParams::BaseFovDeg)
            .Field("MaxSpeedFovDeg", "MaxSpeedFovDeg", &CameraTuningParams::MaxSpeedFovDeg)
            .Field("FovReferenceSpeedKmh", "FovReferenceSpeedKmh", &CameraTuningParams::FovReferenceSpeedKmh)
            .Field("FovBlendRate", "FovBlendRate", &CameraTuningParams::FovBlendRate)
            .Field("ProfileBlendDurationSec", "ProfileBlendDurationSec", &CameraTuningParams::ProfileBlendDurationSec)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& ThirdPersonCameraComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<ThirdPersonCameraComponent>(
            "ThirdPersonCamera",
            "3rd-person spring-arm orbit & profile-blending chase camera controller."
        )
            .Field("enabled", "Enabled", &ThirdPersonCameraComponent::Enabled)
            .Field(
                "target_entity_uuid",
                "TargetEntityUuid",
                &ThirdPersonCameraComponent::TargetEntityUuid,
                core::FieldFlags::Default,
                "UUID of the target entity (takes precedence over target_entity_name)"
            )
            .Field(
                "target_entity_name",
                "TargetEntityName",
                &ThirdPersonCameraComponent::TargetEntityName,
                core::FieldFlags::Default,
                "Fallback name of the target entity if UUID is unset"
            )
            .Field("tuning_profile", "TuningProfile", &ThirdPersonCameraComponent::TuningProfile)
            .Field("orbit_yaw_deg", "OrbitYawDeg", &ThirdPersonCameraComponent::OrbitYawDeg)
            .Field("orbit_pitch_deg", "OrbitPitchDeg", &ThirdPersonCameraComponent::OrbitPitchDeg)
            .Field(
                "current_arm_length_m",
                "CurrentArmLengthM",
                &ThirdPersonCameraComponent::CurrentArmLengthM,
                TelemetryFlags
            )
            .Field(
                "current_profile_blend",
                "CurrentProfileBlend",
                &ThirdPersonCameraComponent::CurrentProfileBlend,
                TelemetryFlags
            )
            .Field("wall_occluded", "WallOccluded", &ThirdPersonCameraComponent::WallOccluded, TelemetryFlags)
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
        {"schema_version", 2},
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
        Staged.Profiles.emplace(Staged.DefaultProfileName, FallbackProfile);
    }
    *this = std::move(Staged);
    return true;
}

bool CameraTuningStore::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "camera_tuning patch must be a JSON object";
        return false;
    }

    auto ValidateParams = [&](const CameraTuningParams& P) -> bool {
        if (P.ArmLengthM <= 0.2f || P.ProbeSphereRadiusM <= 0.02f || P.MinWallClearanceDistM <= 0.05f ||
            P.PitchMinDeg >= P.PitchMaxDeg || P.BaseFovDeg < 20.0f || P.BaseFovDeg > 130.0f ||
            P.MaxSpeedFovDeg < P.BaseFovDeg || P.MaxSpeedFovDeg > 140.0f) {
            OutError = "camera_tuning constraints violated (arm/probe/pitch/FOV bounds)";
            return false;
        }
        return true;
    };

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;
    const bool HasStructuredEnvelope =
        PatchJson.contains("schema_version") || PatchJson.contains("default_profile") || PatchJson.contains("profiles");

    if (HasStructuredEnvelope) {
        for (const auto& [Key, Val] : PatchJson.items()) {
            if (Key == "schema_version") {
                if (!Val.is_number_integer() || Val.get<i32>() < 1) {
                    OutError = "schema_version must be a positive integer";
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
                    if (const auto Existing = NextProfiles.find(ProfName); Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!CameraTuningParams::DescribeType().PatchFromJson(&Base, ProfPatch, OutError) ||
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
        if (!CameraTuningParams::DescribeType().PatchFromJson(&Base, PatchJson, OutError) || !ValidateParams(Base)) {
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

bool CameraTuningStore::LoadFromFile(
    const platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) {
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

bool CameraTuningStore::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalOrPhysicalPath,
    std::string& OutError
) const {
    const std::string Dump = core::ToCanonicalJsonText(ToJson());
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

bool CameraRigSystem::Step(
    world::World& TargetWorld,
    const physics::PhysicsWorld& PhysWorld,
    const core::Vec2& LookDelta,
    f32 DeltaSeconds
) {
    PLANA_PROFILE_SCOPE("CameraRigSystem::Step");
    const f32 SafeDt = std::max(0.0f, DeltaSeconds);
    u32 ActiveCount = 0;

    TargetWorld.EachDeterministic<world::TransformComponent, world::CameraComponent, ThirdPersonCameraComponent>(
        [&](world::EntityId /*CamEntity*/,
            world::TransformComponent& CamTrans,
            world::CameraComponent& Cam,
            ThirdPersonCameraComponent& Rig) {
            if (!Rig.Enabled) {
                return;
            }
            bool NeedsResolve = !Rig.TargetEntity.IsValid() || !TargetWorld.IsAlive(Rig.TargetEntity);
            if (!NeedsResolve && Rig.TargetEntityUuid.IsValid()) {
                if (TargetWorld.GetUuid(Rig.TargetEntity) != Rig.TargetEntityUuid) {
                    NeedsResolve = true;
                }
            } else if (!NeedsResolve && !Rig.TargetEntityName.empty()) {
                const auto* NameComp = TargetWorld.TryGet<world::NameComponent>(Rig.TargetEntity);
                if (NameComp == nullptr || NameComp->Name != Rig.TargetEntityName) {
                    NeedsResolve = true;
                }
            }
            if (NeedsResolve) {
                Rig.TargetEntity = world::EntityId{};
                if (Rig.TargetEntityUuid.IsValid()) {
                    Rig.TargetEntity = TargetWorld.FindEntityByUuid(Rig.TargetEntityUuid);
                }
                if (!Rig.TargetEntity.IsValid() && !Rig.TargetEntityName.empty()) {
                    Rig.TargetEntity = TargetWorld.FindEntityByName(Rig.TargetEntityName);
                }
            }
            if (!Rig.TargetEntity.IsValid()) {
                return;
            }
            const auto* TargetTrans = TargetWorld.TryGet<world::TransformComponent>(Rig.TargetEntity);
            if (TargetTrans == nullptr) {
                return;
            }

            ++ActiveCount;
            const CameraTuningParams& TargetParams = Tuning.GetProfile(Rig.TuningProfile);
            if (!Rig.HasInitializedBlend) {
                Rig.ActiveBlendTargetProfile = Rig.TuningProfile;
                Rig.BlendStartParams = TargetParams;
                Rig.CurrentProfileBlend = 1.0f;
                Rig.CurrentArmLengthM = TargetParams.ArmLengthM;
                Rig.HasInitializedBlend = true;
            } else if (Rig.ActiveBlendTargetProfile != Rig.TuningProfile) {
                const CameraTuningParams& PrevTarget = Tuning.GetProfile(Rig.ActiveBlendTargetProfile);
                Rig.BlendStartParams = BlendCameraParams(Rig.BlendStartParams, PrevTarget, Rig.CurrentProfileBlend);
                Rig.ActiveBlendTargetProfile = Rig.TuningProfile;
                Rig.CurrentProfileBlend = 0.0f;
            }

            if (Rig.CurrentProfileBlend < 1.0f) {
                const f32 BlendRate = 1.0f / std::max(0.01f, TargetParams.ProfileBlendDurationSec);
                Rig.CurrentProfileBlend = std::min(1.0f, Rig.CurrentProfileBlend + BlendRate * SafeDt);
            }
            const CameraTuningParams Params =
                BlendCameraParams(Rig.BlendStartParams, TargetParams, Rig.CurrentProfileBlend);

            // Apply player orbit look delta (RH +Y up, +Z forward at Yaw=0, screen-right = -X).
            if (glm::dot(LookDelta, LookDelta) > 1e-6f) {
                Rig.OrbitYawDeg = WrapSignedDegrees(Rig.OrbitYawDeg - LookDelta.x * Params.LookSensitivityDegPerUnit);
                Rig.OrbitPitchDeg = std::clamp(
                    Rig.OrbitPitchDeg + LookDelta.y * Params.LookSensitivityDegPerUnit,
                    Params.PitchMinDeg,
                    Params.PitchMaxDeg
                );
                Rig.ManualLookCooldownSec = Params.ManualLookCooldownSec;
            } else {
                Rig.ManualLookCooldownSec = std::max(0.0f, Rig.ManualLookCooldownSec - SafeDt);
            }

            // Resolve active focus entity (defaults to TargetEntity unless overridden by game logic).
            world::EntityId ActiveFocusEntity = Rig.TargetEntity;
            const world::TransformComponent* FocusTrans = TargetTrans;
            world::EntityId SecondaryIgnoreEntity{};
            if (Rig.FocusEntity.IsValid() && TargetWorld.IsAlive(Rig.FocusEntity)) {
                if (const auto* OverrideTrans = TargetWorld.TryGet<world::TransformComponent>(Rig.FocusEntity)) {
                    ActiveFocusEntity = Rig.FocusEntity;
                    FocusTrans = OverrideTrans;
                    if (ActiveFocusEntity != Rig.TargetEntity) {
                        SecondaryIgnoreEntity = ActiveFocusEntity;
                    }
                }
            }

            // Read focus entity linear velocity generically from RigidBody or CharacterController.
            core::Vec3 FocusVel{0.0f, 0.0f, 0.0f};
            if (const auto* Rb = TargetWorld.TryGet<physics::RigidBodyComponent>(ActiveFocusEntity)) {
                FocusVel = Rb->LinearVelocity;
            } else if (
                const auto* FocusChar = TargetWorld.TryGet<physics::CharacterControllerComponent>(ActiveFocusEntity)
            ) {
                FocusVel = FocusChar->Velocity;
            }

            const f32 FocusSpeedMps = glm::length(FocusVel);
            const f32 FocusSpeedKmh = FocusSpeedMps * 3.6f;
            const core::Vec3 FocusHeading = FocusTrans->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
            const f32 FocusForwardSpeedKmh = glm::dot(FocusVel, FocusHeading) * 3.6f;

            // Optional chase auto-align behind moving focus entity after manual-look cooldown.
            if (Params.AutoAlignStrength > 0.0f && Rig.ManualLookCooldownSec <= 0.0f &&
                FocusForwardSpeedKmh >= Params.AutoAlignMinSpeedKmh) {
                const f32 DesiredYawDeg = glm::degrees(std::atan2(FocusHeading.x, FocusHeading.z));
                const f32 DeltaYaw = WrapSignedDegrees(DesiredYawDeg - Rig.OrbitYawDeg);
                const f32 AlignAlpha = 1.0f - std::exp(-Params.AutoAlignStrength * SafeDt);
                Rig.OrbitYawDeg = WrapSignedDegrees(Rig.OrbitYawDeg + DeltaYaw * AlignAlpha);
            }

            const f32 YawRad = glm::radians(Rig.OrbitYawDeg);
            const f32 PitchRad = glm::radians(Rig.OrbitPitchDeg);
            if (auto* CharCtrl = TargetWorld.TryGet<physics::CharacterControllerComponent>(Rig.TargetEntity)) {
                CharCtrl->ReferenceYawRad = YawRad;
            }

            const core::Vec3 RightHoriz{-std::cos(YawRad), 0.0f, std::sin(YawRad)};
            const core::Vec3 PivotOffsetWorld = Params.PivotOffset + RightHoriz * Params.ShoulderOffset.x +
                core::Vec3{0.0f, Params.ShoulderOffset.y, 0.0f} + FocusVel * Params.LookAheadPerMps;
            const core::WorldPos64 PivotWorld = FocusTrans->Position.Translated(PivotOffsetWorld);

            const core::Vec3 LookDir = glm::normalize(
                core::Vec3{
                    std::sin(YawRad) * std::cos(PitchRad),
                    -std::sin(PitchRad),
                    std::cos(YawRad) * std::cos(PitchRad),
                }
            );

            const f32 DesiredArmM = Params.ArmLengthM;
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
                Probe.IgnoreEntity2 = SecondaryIgnoreEntity;

                const physics::SweepHit Hit = PhysWorld.SweepSphereClosest(Probe);
                if (Hit.Hit) {
                    Rig.WallOccluded = true;
                    AllowedArmM =
                        std::max(Params.MinWallClearanceDistM, static_cast<f32>(Hit.Fraction) * DesiredArmM - 0.04f);
                }
            }

            if (AllowedArmM < Rig.CurrentArmLengthM) {
                // Clamp immediately on wall impact so camera never clips inside geometry.
                Rig.CurrentArmLengthM = AllowedArmM;
            } else {
                const f32 RecoverAlpha = 1.0f - std::exp(-Params.CollisionRecoverRate * SafeDt);
                Rig.CurrentArmLengthM = glm::mix(Rig.CurrentArmLengthM, AllowedArmM, RecoverAlpha);
            }

            const f32 SpeedRatio = (Params.MaxSpeedFovDeg > Params.BaseFovDeg + 0.01f)
                ? std::clamp(FocusSpeedKmh / std::max(1.0f, Params.FovReferenceSpeedKmh), 0.0f, 1.0f)
                : 0.0f;
            const f32 TargetFovDeg = glm::mix(Params.BaseFovDeg, Params.MaxSpeedFovDeg, SpeedRatio);
            const f32 FovAlpha = (SafeDt > 0.0f) ? (1.0f - std::exp(-Params.FovBlendRate * SafeDt)) : 1.0f;
            Cam.FovYDegrees = glm::mix(Cam.FovYDegrees, TargetFovDeg, FovAlpha);

            CamTrans.Position = PivotWorld.Translated(-LookDir * Rig.CurrentArmLengthM);
            CamTrans.SetLookAt(PivotWorld);
        }
    );

    LastActiveRigCount = ActiveCount;
    return ActiveCount > 0u;
}

nlohmann::json CameraRigSystem::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::runtime::CameraRigSystem"},
        {"active_rigs", LastActiveRigCount},
        {"tuning", Tuning.Inspect()},
    };
}

}  // namespace plana::runtime
