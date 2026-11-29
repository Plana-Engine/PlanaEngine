#include <algorithm>
#include <cmath>
#include <format>
#include <nlohmann/json.hpp>

#include "PhysicsWorldInternal.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"

namespace plana::physics {

namespace {

[[nodiscard]] std::span<const core::EnumEntry> GetCharacterStateEnumEntries() {
    static const std::array<core::EnumEntry, 7> Entries = {{
        {.Name = "Grounded", .Value = static_cast<i64>(CharacterMovementState::Grounded)},
        {.Name = "Jumping", .Value = static_cast<i64>(CharacterMovementState::Jumping)},
        {.Name = "Falling", .Value = static_cast<i64>(CharacterMovementState::Falling)},
        {.Name = "Crouching", .Value = static_cast<i64>(CharacterMovementState::Crouching)},
        {.Name = "EnteringVehicle",
         .Value = static_cast<i64>(CharacterMovementState::EnteringVehicle)},
        {.Name = "DrivingVehicle",
         .Value = static_cast<i64>(CharacterMovementState::DrivingVehicle)},
        {.Name = "ExitingVehicle",
         .Value = static_cast<i64>(CharacterMovementState::ExitingVehicle)},
    }};
    return Entries;
}

[[nodiscard]] JPH::RefConst<JPH::Shape> BuildFootAnchoredCapsule(JoltSimulationState& Sim,
                                                                 f32 Radius, f32 HalfHeight) {
    const f32 SafeR = std::max(0.08f, Radius);
    const f32 SafeHh = std::max(0.05f, HalfHeight);
    const SurfacePhysicsMaterial* CharMat =
        Sim.JoltMaterials[static_cast<usize>(SurfaceType::Character)].GetPtr();

    JPH::CapsuleShapeSettings CapSettings(SafeHh, SafeR, CharMat);
    auto CapRes = CapSettings.Create();
    JPH::RotatedTranslatedShapeSettings OffsetSettings(JPH::Vec3(0.0f, SafeHh + SafeR, 0.0f),
                                                       JPH::Quat::sIdentity(), CapRes.Get());
    return OffsetSettings.Create().Get();
}

[[nodiscard]] core::Quat ShortestArcSlerp(const core::Quat& Qa, const core::Quat& Qb,
                                          f32 Alpha) noexcept {
    const f32 Clamped = std::clamp(Alpha, 0.0f, 1.0f);
    const core::Quat NormA = SafeNormalizeQuat(Qa);
    const core::Quat NormB = SafeNormalizeQuat(Qb);
    const core::Quat SafeB = (glm::dot(NormA, NormB) < 0.0f) ? -NormB : NormB;
    return SafeNormalizeQuat(glm::slerp(NormA, SafeB, Clamped));
}

}  // namespace

const char* CharacterMovementStateToString(CharacterMovementState State) noexcept {
    switch (State) {
        case CharacterMovementState::Grounded:
            return "Grounded";
        case CharacterMovementState::Jumping:
            return "Jumping";
        case CharacterMovementState::Falling:
            return "Falling";
        case CharacterMovementState::Crouching:
            return "Crouching";
        case CharacterMovementState::EnteringVehicle:
            return "EnteringVehicle";
        case CharacterMovementState::DrivingVehicle:
            return "DrivingVehicle";
        case CharacterMovementState::ExitingVehicle:
            return "ExitingVehicle";
        default:
            return "Unknown";
    }
}

const core::TypeDescriptor& CharacterTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterTuningParams>(
            "CharacterTuningParams",
            "Declarative Jolt CharacterVirtual locomotion & vehicle enter/exit tuning.")
            .Field("CapsuleRadiusM", "CapsuleRadiusM", &CharacterTuningParams::CapsuleRadiusM)
            .Field("StandingCapsuleHalfHeightM", "StandingCapsuleHalfHeightM",
                   &CharacterTuningParams::StandingCapsuleHalfHeightM)
            .Field("CrouchCapsuleHalfHeightM", "CrouchCapsuleHalfHeightM",
                   &CharacterTuningParams::CrouchCapsuleHalfHeightM)
            .Field("CharacterMassKg", "CharacterMassKg", &CharacterTuningParams::CharacterMassKg)
            .Field("MaxPushStrengthN", "MaxPushStrengthN", &CharacterTuningParams::MaxPushStrengthN)
            .Field("WalkSpeedMps", "WalkSpeedMps", &CharacterTuningParams::WalkSpeedMps)
            .Field("SprintSpeedMps", "SprintSpeedMps", &CharacterTuningParams::SprintSpeedMps)
            .Field("CrouchSpeedMps", "CrouchSpeedMps", &CharacterTuningParams::CrouchSpeedMps)
            .Field("GroundAccelerationMps2", "GroundAccelerationMps2",
                   &CharacterTuningParams::GroundAccelerationMps2)
            .Field("GroundDecelerationMps2", "GroundDecelerationMps2",
                   &CharacterTuningParams::GroundDecelerationMps2)
            .Field("AirControlAccelerationMps2", "AirControlAccelerationMps2",
                   &CharacterTuningParams::AirControlAccelerationMps2)
            .Field("JumpVelocityMps", "JumpVelocityMps", &CharacterTuningParams::JumpVelocityMps)
            .Field("CoyoteTimeSec", "CoyoteTimeSec", &CharacterTuningParams::CoyoteTimeSec)
            .Field("JumpBufferTimeSec", "JumpBufferTimeSec",
                   &CharacterTuningParams::JumpBufferTimeSec)
            .Field("GravityScale", "GravityScale", &CharacterTuningParams::GravityScale)
            .Field("MaxSlopeAngleDeg", "MaxSlopeAngleDeg", &CharacterTuningParams::MaxSlopeAngleDeg)
            .Field("MaxStepHeightM", "MaxStepHeightM", &CharacterTuningParams::MaxStepHeightM)
            .Field("StickToFloorStepDownM", "StickToFloorStepDownM",
                   &CharacterTuningParams::StickToFloorStepDownM)
            .Field("TurnSpeedDegPerSec", "TurnSpeedDegPerSec",
                   &CharacterTuningParams::TurnSpeedDegPerSec)
            .Field("EnterVehicleMaxRadiusM", "EnterVehicleMaxRadiusM",
                   &CharacterTuningParams::EnterVehicleMaxRadiusM)
            .Field("EnterTransitionDurationSec", "EnterTransitionDurationSec",
                   &CharacterTuningParams::EnterTransitionDurationSec)
            .Field("ExitTransitionDurationSec", "ExitTransitionDurationSec",
                   &CharacterTuningParams::ExitTransitionDurationSec)
            .Field("MaxSafeExitVehicleSpeedKmh", "MaxSafeExitVehicleSpeedKmh",
                   &CharacterTuningParams::MaxSafeExitVehicleSpeedKmh)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& CharacterControllerComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    constexpr core::FieldFlags CommandFlags =
        core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<CharacterControllerComponent>(
            "CharacterController",
            "3rd-person Jolt CharacterVirtual controller with vehicle enter/exit state machine.")
            .Field("enabled", "Enabled", &CharacterControllerComponent::Enabled)
            .Field("player_controlled", "PlayerControlled",
                   &CharacterControllerComponent::PlayerControlled)
            .Field("tuning_profile", "TuningProfile", &CharacterControllerComponent::TuningProfile)
            .Field("move_input", "MoveInput", &CharacterControllerComponent::MoveInput,
                   CommandFlags)
            .Field("reference_yaw_rad", "ReferenceYawRad",
                   &CharacterControllerComponent::ReferenceYawRad, CommandFlags)
            .Field("sprint_held", "SprintHeld", &CharacterControllerComponent::SprintHeld,
                   CommandFlags)
            .Field("crouch_held", "CrouchHeld", &CharacterControllerComponent::CrouchHeld,
                   CommandFlags)
            .Field("jump_requested", "JumpRequested", &CharacterControllerComponent::JumpRequested,
                   CommandFlags)
            .Field("interact_requested", "InteractRequested",
                   &CharacterControllerComponent::InteractRequested, CommandFlags)
            .EnumField("state", "State", &CharacterControllerComponent::State,
                       GetCharacterStateEnumEntries(), TelemetryFlags)
            .Field("velocity", "Velocity", &CharacterControllerComponent::Velocity, TelemetryFlags)
            .Field("horizontal_speed_mps", "HorizontalSpeedMps",
                   &CharacterControllerComponent::HorizontalSpeedMps, TelemetryFlags)
            .Field("is_grounded", "IsGrounded", &CharacterControllerComponent::IsGrounded,
                   TelemetryFlags)
            .EnumField("ground_surface", "GroundSurface",
                       &CharacterControllerComponent::GroundSurface, GetSurfaceTypeEnumEntries(),
                       TelemetryFlags)
            .Field("occupied_vehicle_name", "OccupiedVehicleName",
                   &CharacterControllerComponent::OccupiedVehicleName, TelemetryFlags)
            .Build();
    return Descriptor;
}

CharacterTuningStore::CharacterTuningStore() {
    ResetDefaults();
}

void CharacterTuningStore::ResetDefaults() {
    DefaultProfileName = "default";
    Profiles.clear();
    FallbackProfile = CharacterTuningParams{};
    Profiles.emplace("default", FallbackProfile);
    ++Revision;
}

const CharacterTuningParams& CharacterTuningStore::GetProfile(std::string_view ProfileName) const {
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

bool CharacterTuningStore::HasProfile(std::string_view ProfileName) const {
    return Profiles.find(std::string(ProfileName)) != Profiles.end();
}

void CharacterTuningStore::SetProfile(std::string ProfileName,
                                      const CharacterTuningParams& Params) {
    Profiles[std::move(ProfileName)] = Params;
    ++Revision;
}

nlohmann::json CharacterTuningStore::ToJson() const {
    std::vector<std::string> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames);

    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const std::string& Name : SortedNames) {
        ProfilesJson[Name] =
            CharacterTuningParams::DescribeType().SerializeToJson(&Profiles.at(Name));
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

bool CharacterTuningStore::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "character_tuning root must be a JSON object";
        return false;
    }
    CharacterTuningStore Staged = *this;
    Staged.Profiles.clear();
    if (!Staged.PatchFromJson(RootJson, OutError)) {
        return false;
    }
    if (Staged.Profiles.empty()) {
        OutError = "character_tuning must contain at least one profile";
        return false;
    }
    *this = std::move(Staged);
    ++Revision;
    return true;
}

bool CharacterTuningStore::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "character_tuning patch must be a JSON object";
        return false;
    }

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;

    const bool HasEnvelope = PatchJson.contains("profiles") ||
                             PatchJson.contains("default_profile") ||
                             PatchJson.contains("schema_version");

    const auto ValidateParams = [&](const CharacterTuningParams& P) -> bool {
        if (P.CapsuleRadiusM < 0.08f || P.StandingCapsuleHalfHeightM < 0.10f ||
            P.CrouchCapsuleHalfHeightM < 0.05f ||
            P.CrouchCapsuleHalfHeightM > P.StandingCapsuleHalfHeightM || P.CharacterMassKg < 5.0f ||
            P.WalkSpeedMps < 0.1f || P.SprintSpeedMps < P.WalkSpeedMps || P.MaxStepHeightM < 0.0f ||
            P.StickToFloorStepDownM < 0.0f) {
            OutError = "character_tuning constraints violated";
            return false;
        }
        return true;
    };

    if (HasEnvelope) {
        for (const auto& [Key, Val] : PatchJson.items()) {
            if (Key == "schema_version") {
                if (!Val.is_number_integer() || Val.get<i32>() != 1) {
                    OutError = "unsupported character_tuning schema_version";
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
                    CharacterTuningParams Base = FallbackProfile;
                    if (const auto Existing = NextProfiles.find(ProfName);
                        Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!CharacterTuningParams::DescribeType().PatchFromJson(&Base, ProfPatch,
                                                                             OutError) ||
                        !ValidateParams(Base)) {
                        return false;
                    }
                    NextProfiles[ProfName] = Base;
                }
            } else {
                OutError = std::format("unknown character_tuning key '{}'", Key);
                return false;
            }
        }
    } else {
        CharacterTuningParams Base = GetProfile(NextDefault);
        if (!CharacterTuningParams::DescribeType().PatchFromJson(&Base, PatchJson, OutError) ||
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

bool CharacterTuningStore::LoadFromFile(const platform::VirtualFileSystem& Vfs,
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

bool CharacterTuningStore::SaveToFile(platform::VirtualFileSystem& Vfs,
                                      std::string_view LogicalOrPhysicalPath,
                                      std::string& OutError) const {
    const std::string Dump = ToJson().dump(2) + "\n";
    if (!Vfs.WriteTextAtomic(LogicalOrPhysicalPath, Dump)) {
        OutError = std::format("failed writing '{}'", LogicalOrPhysicalPath);
        return false;
    }
    return true;
}

nlohmann::json CharacterTuningStore::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
}

namespace {

void SyncCharacterPresence(JoltSimulationState& Sim, TrackedCharacterRecord& Record,
                           bool ActiveInWorld) {
    if (Record.Character == nullptr) {
        return;
    }
    JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();
    const JPH::BodyID InnerId = Record.Character->GetInnerBodyID();

    if (!ActiveInWorld) {
        if (Record.RegisteredInVsCharacter) {
            Sim.CharacterVsCharacter.Remove(Record.Character.GetPtr());
            Record.RegisteredInVsCharacter = false;
        }
        Record.Character->SetInnerBodyShape(Sim.EmptyCharacterShape.GetPtr());
        if (!InnerId.IsInvalid() && BodyIface.IsActive(InnerId)) {
            BodyIface.DeactivateBody(InnerId);
        }
        return;
    }

    if (!Record.RegisteredInVsCharacter) {
        Sim.CharacterVsCharacter.Add(Record.Character.GetPtr());
        Record.RegisteredInVsCharacter = true;
    }
    const JPH::Shape* TargetShape =
        Record.UsingCrouchShape ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr();
    if (Record.Character->GetShape() != TargetShape ||
        (!InnerId.IsInvalid() && BodyIface.GetShape(InnerId) != TargetShape)) {
        Record.Character->SetInnerBodyShape(TargetShape);
    }
    if (!InnerId.IsInvalid() && !BodyIface.IsActive(InnerId)) {
        BodyIface.ActivateBody(InnerId);
    }
}

[[nodiscard]] core::WorldPos64 FindSafeVehicleExitPosition(
    const PhysicsWorld& PhysWorld, world::EntityId CharEntity, world::EntityId VehEntity,
    const core::WorldPos64& VehPos, const core::Quat& VehRot, const VehicleTuningParams& VehTuning,
    const CharacterTuningParams& CharTuning) {
    const f32 TotalHalfHeight = CharTuning.StandingCapsuleHalfHeightM + CharTuning.CapsuleRadiusM;
    const core::WorldPos64 SweepOrigin =
        VehPos.Translated(VehRot * core::Vec3{0.0f, TotalHalfHeight + 0.35f, 0.0f});

    // Test left door (+X in +Z-forward RH or configured offset), right door, and roof fallback.
    const std::array<core::Vec3, 3> Candidates = {{
        VehTuning.LeftExitLocalOffset,
        VehTuning.RightExitLocalOffset,
        VehTuning.TopExitLocalOffset,
    }};

    const u32 ObstacleMask = LayerBit(PhysicsLayer::StaticWorld) |
                             LayerBit(PhysicsLayer::DynamicProp) |
                             LayerBit(PhysicsLayer::VehicleChassis);

    for (usize Idx = 0; Idx < Candidates.size(); ++Idx) {
        const core::WorldPos64 FootCandidate = VehPos.Translated(VehRot * Candidates[Idx]);
        const core::WorldPos64 CapsuleCenterCandidate =
            FootCandidate.Translated(core::Vec3{0.0f, TotalHalfHeight + 0.05f, 0.0f});

        CapsuleSweepQuery Sweep{};
        Sweep.Start = SweepOrigin;
        Sweep.End = CapsuleCenterCandidate;
        Sweep.Radius = CharTuning.CapsuleRadiusM * 0.92f;
        Sweep.HalfHeight = CharTuning.StandingCapsuleHalfHeightM * 0.90f;
        Sweep.LayerMask = ObstacleMask;
        Sweep.IgnoreEntity1 = VehEntity;
        Sweep.IgnoreEntity2 = CharEntity;

        const SweepHit Hit = PhysWorld.SweepCapsuleClosest(Sweep);
        if (!Hit.Hit || Idx + 1u == Candidates.size()) {
            // Snap down to nearby floor if available so exiting on uneven terrain lands cleanly.
            RaycastQuery FloorRay{};
            FloorRay.Origin = FootCandidate.Translated(core::Vec3{0.0f, 1.10f, 0.0f});
            FloorRay.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
            FloorRay.MaxDistance = 2.40;
            FloorRay.LayerMask = ObstacleMask;
            FloorRay.IgnoreEntity1 = VehEntity;
            FloorRay.IgnoreEntity2 = CharEntity;
            const RaycastHit FloorHit = PhysWorld.RaycastClosest(FloorRay);
            if (FloorHit.Hit && Idx + 1u < Candidates.size()) {
                return FloorHit.Position.Translated(core::Vec3{0.0f, 0.02f, 0.0f});
            }
            return FootCandidate;
        }
    }

    return VehPos.Translated(VehRot * VehTuning.TopExitLocalOffset);
}

}  // namespace

void DestroyTrackedCharacter(JoltSimulationState& Sim, world::EntityId Entity,
                             world::World* OptionalWorld) {
    if (!Entity.IsValid()) {
        return;
    }
    const u64 Key = Entity.Pack64();
    const auto Found = Sim.CharactersByEntity.find(Key);
    if (Found == Sim.CharactersByEntity.end()) {
        return;
    }

    TrackedCharacterRecord& Record = *Found->second;
    if (OptionalWorld != nullptr && Record.OccupiedVehicle.IsValid()) {
        if (auto* Veh = OptionalWorld->TryGet<VehicleComponent>(Record.OccupiedVehicle)) {
            if (Veh->DriverEntity == Entity) {
                Veh->DriverEntity = world::EntityId{};
                Veh->ThrottleInput = 0.0f;
                Veh->BrakeInput = 0.0f;
                Veh->SteerInput = 0.0f;
                Veh->HandbrakeInput = false;
                Veh->HornActive = false;
                Veh->ParkingBrakeEngaged = true;
            }
        }
    }
    if (Record.RegisteredInVsCharacter && Record.Character != nullptr) {
        Sim.CharacterVsCharacter.Remove(Record.Character.GetPtr());
        Record.RegisteredInVsCharacter = false;
    }
    Record.Character = nullptr;
    if (const auto BodyIt = Sim.BodiesByEntity.find(Key);
        BodyIt != Sim.BodiesByEntity.end() &&
        BodyIt->second.Owner == BodyOwnerKind::CharacterInner) {
        Sim.BodiesByEntity.erase(BodyIt);
    }
    Sim.CharactersByEntity.erase(Found);
}

void DestroyAllTrackedCharacters(JoltSimulationState& Sim) {
    std::vector<u64> Keys;
    Keys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        Keys.push_back(Key);
    }
    std::ranges::sort(Keys);
    for (const u64 Key : Keys) {
        DestroyTrackedCharacter(Sim, world::EntityId::Unpack64(Key), nullptr);
    }
    Sim.NextCharacterId = 1u;
}

void SyncCharactersFromWorld(PhysicsWorld::ImplState& State, JoltSimulationState& Sim,
                             world::World& TargetWorld, f64 /*FixedDeltaSeconds*/) {
    PLANA_PROFILE_SCOPE("PhysicsWorld::SyncCharactersFromWorld");

    JPH::BodyInterface& BodyIface = Sim.JoltSystem.GetBodyInterface();

    std::vector<u64> StaleKeys;
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        const world::EntityId Ent = world::EntityId::Unpack64(Key);
        const auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Ent);
        const auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Ent);
        if (!TargetWorld.IsAlive(Ent) || Trans == nullptr || Char == nullptr || !Char->Enabled ||
            Sim.VehiclesByEntity.contains(Key)) {
            StaleKeys.push_back(Key);
        }
    }
    std::ranges::sort(StaleKeys);
    for (const u64 Key : StaleKeys) {
        DestroyTrackedCharacter(Sim, world::EntityId::Unpack64(Key), &TargetWorld);
    }

    const u32 CharCollideMask = LayerBit(PhysicsLayer::StaticWorld) |
                                LayerBit(PhysicsLayer::DynamicProp) |
                                LayerBit(PhysicsLayer::VehicleChassis);
    const MaskedObjectLayerFilter ObjFilter(CharCollideMask);

    TargetWorld.EachDeterministic<world::TransformComponent, CharacterControllerComponent>(
        [&](world::EntityId Entity, const world::TransformComponent& Trans,
            const CharacterControllerComponent& Char) {
            if (!Char.Enabled) {
                return;
            }
            const u64 Key = Entity.Pack64();
            if (Sim.VehiclesByEntity.contains(Key)) {
                PLANA_LOG_WARN("Physics",
                               "Entity #{} has both enabled Vehicle and CharacterController; "
                               "skipping CharacterController",
                               Entity.Index);
                return;
            }
            const CharacterTuningParams& Tuning =
                State.CharacterTuning.GetProfile(Char.TuningProfile);
            const core::Quat SafeRot = SafeNormalizeQuat(Trans.Rotation);

            auto ExistingIt = Sim.CharactersByEntity.find(Key);
            if (ExistingIt == Sim.CharactersByEntity.end()) {
                // CharacterInner takes authoritative ownership over any StandaloneCollider on this
                // entity.
                if (const auto OldBodyIt = Sim.BodiesByEntity.find(Key);
                    OldBodyIt != Sim.BodiesByEntity.end()) {
                    if (OldBodyIt->second.Owner == BodyOwnerKind::StandaloneCollider &&
                        !OldBodyIt->second.BodyId.IsInvalid()) {
                        BodyIface.RemoveBody(OldBodyIt->second.BodyId);
                        BodyIface.DestroyBody(OldBodyIt->second.BodyId);
                    }
                    Sim.BodiesByEntity.erase(OldBodyIt);
                }

                auto Rec = std::make_unique<TrackedCharacterRecord>();
                Rec->Entity = Entity;
                Rec->OccupiedVehicle = Char.OccupiedVehicle;
                Rec->ProfileName = Char.TuningProfile;
                Rec->ActiveTuning = Tuning;
                Rec->AppliedTuningRevision = State.CharacterTuning.GetRevision();
                Rec->StandingShape = BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM,
                                                              Tuning.StandingCapsuleHalfHeightM);
                Rec->CrouchingShape = BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM,
                                                               Tuning.CrouchCapsuleHalfHeightM);
                Rec->LastPosition = Trans.Position;
                Rec->LastRotation = SafeRot;
                Rec->CachedState = Char.State;
                Rec->CachedGrounded = Char.IsGrounded;

                JPH::CharacterVirtualSettings CharSettings;
                CharSettings.mID = JPH::CharacterID(Sim.NextCharacterId++);
                CharSettings.mShape = Rec->StandingShape;
                CharSettings.mInnerBodyShape =
                    Char.IsInVehicle() ? Sim.EmptyCharacterShape : Rec->StandingShape;
                CharSettings.mInnerBodyLayer = ToObjectLayer(PhysicsLayer::Character);
                CharSettings.mMass = std::max(5.0f, Tuning.CharacterMassKg);
                CharSettings.mMaxStrength = std::max(10.0f, Tuning.MaxPushStrengthN);
                CharSettings.mMaxSlopeAngle =
                    JPH::DegreesToRadians(std::clamp(Tuning.MaxSlopeAngleDeg, 15.0f, 80.0f));
                CharSettings.mSupportingVolume =
                    JPH::Plane(JPH::Vec3::sAxisY(), -Tuning.CapsuleRadiusM);
                CharSettings.mEnhancedInternalEdgeRemoval = true;

                Rec->Character =
                    new JPH::CharacterVirtual(&CharSettings, ToJoltRVec3(Trans.Position),
                                              ToJoltQuat(SafeRot), Key, &Sim.JoltSystem);
                Rec->Character->SetListener(&Sim.CharacterContactCollector);
                Rec->Character->SetCharacterVsCharacterCollision(&Sim.CharacterVsCharacter);

                const JPH::BodyID InnerId = Rec->Character->GetInnerBodyID();
                if (!InnerId.IsInvalid()) {
                    BodyIface.SetUserData(InnerId, Key);
                    {
                        JPH::BodyLockWrite Lock(Sim.JoltSystem.GetBodyLockInterface(), InnerId);
                        if (Lock.Succeeded()) {
                            Lock.GetBody().SetAllowSleeping(false);
                        }
                    }
                    Sim.BodiesByEntity[Key] = TrackedBodyRecord{
                        .Entity = Entity,
                        .BodyId = InnerId,
                        .MotionKind = BodyMotionKind::Kinematic,
                        .Layer = PhysicsLayer::Character,
                        .Surface = SurfaceType::Character,
                        .Owner = BodyOwnerKind::CharacterInner,
                        .LastPosition = Trans.Position,
                        .LastRotation = SafeRot,
                    };
                }

                SyncCharacterPresence(Sim, *Rec, !Char.IsInVehicle());
                Sim.CharactersByEntity.emplace(Key, std::move(Rec));
                return;
            }

            TrackedCharacterRecord& Record = *ExistingIt->second;
            Record.CachedState = Char.State;
            Record.CachedGrounded = Char.IsGrounded;

            if (Record.AppliedTuningRevision != State.CharacterTuning.GetRevision() ||
                Record.ProfileName != Char.TuningProfile) {
                Record.ProfileName = Char.TuningProfile;
                Record.ActiveTuning = Tuning;
                Record.AppliedTuningRevision = State.CharacterTuning.GetRevision();
                Record.StandingShape = BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM,
                                                                Tuning.StandingCapsuleHalfHeightM);
                Record.CrouchingShape = BuildFootAnchoredCapsule(Sim, Tuning.CapsuleRadiusM,
                                                                 Tuning.CrouchCapsuleHalfHeightM);
                if (Record.Character != nullptr) {
                    Record.Character->SetMass(std::max(5.0f, Tuning.CharacterMassKg));
                    Record.Character->SetMaxStrength(std::max(10.0f, Tuning.MaxPushStrengthN));
                    Record.Character->SetMaxSlopeAngle(
                        JPH::DegreesToRadians(std::clamp(Tuning.MaxSlopeAngleDeg, 15.0f, 80.0f)));
                    Record.Character->SetSupportingVolume(
                        JPH::Plane(JPH::Vec3::sAxisY(), -Tuning.CapsuleRadiusM));
                    const JPH::Shape* TargetShape = Record.UsingCrouchShape
                                                        ? Record.CrouchingShape.GetPtr()
                                                        : Record.StandingShape.GetPtr();
                    const QueryBodyExclusionFilter BodyFilter(
                        Record.Character->GetInnerBodyID(), JPH::BodyID{}, true,
                        &Sim.JoltSystem.GetBodyLockInterface());
                    (void)Record.Character->SetShape(
                        TargetShape, FLT_MAX, JPH::BroadPhaseLayerFilter{}, ObjFilter, BodyFilter,
                        JPH::ShapeFilter{}, *Sim.TempAllocator);
                    SyncCharacterPresence(Sim, Record, !Char.IsInVehicle());
                }
            }

            // Detect external ECS teleports when not locked inside a vehicle.
            if (!Char.IsInVehicle()) {
                const bool Teleported =
                    (Trans.Position.DistanceSquaredTo(Record.LastPosition) > 1e-8) ||
                    (std::abs(glm::dot(SafeRot, SafeNormalizeQuat(Record.LastRotation))) <
                     0.99999f);
                if (Teleported && Record.Character != nullptr) {
                    Record.Character->SetPosition(ToJoltRVec3(Trans.Position));
                    Record.Character->SetRotation(ToJoltQuat(SafeRot));
                    Record.LastPosition = Trans.Position;
                    Record.LastRotation = SafeRot;
                }
            }
        });
}

void StepCharacters(PhysicsWorld& PhysWorld, PhysicsWorld::ImplState& State,
                    JoltSimulationState& Sim, world::World& TargetWorld, f64 FixedDeltaSeconds) {
    if (Sim.CharactersByEntity.empty() || FixedDeltaSeconds <= 0.0) {
        return;
    }

    const auto Dt = static_cast<f32>(FixedDeltaSeconds);

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    const u32 CharCollideMask = LayerBit(PhysicsLayer::StaticWorld) |
                                LayerBit(PhysicsLayer::DynamicProp) |
                                LayerBit(PhysicsLayer::VehicleChassis);
    const MaskedObjectLayerFilter ObjFilter(CharCollideMask);

    for (const u64 Key : SortedKeys) {
        TrackedCharacterRecord& Record = *Sim.CharactersByEntity.at(Key);
        auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity);
        if (Char == nullptr || !Char->Enabled || Record.Character == nullptr) {
            continue;
        }

        const CharacterTuningParams& Tuning = Record.ActiveTuning;

        // 1. Handle active vehicle occupancy (EnteringVehicle / DrivingVehicle).
        if (Char->State == CharacterMovementState::EnteringVehicle ||
            Char->State == CharacterMovementState::DrivingVehicle) {
            auto* Veh = TargetWorld.TryGet<VehicleComponent>(Char->OccupiedVehicle);
            const auto* VehTrans =
                TargetWorld.TryGet<world::TransformComponent>(Char->OccupiedVehicle);
            if (!TargetWorld.IsAlive(Char->OccupiedVehicle) || Veh == nullptr || !Veh->Enabled ||
                VehTrans == nullptr) {
                // Vehicle disappeared -> upright capsule to pure yaw & eject cleanly to Falling.
                const core::Vec3 PrevFwd = Record.LastRotation * core::Vec3{0.0f, 0.0f, 1.0f};
                const f32 UprightYaw = (PrevFwd.x * PrevFwd.x + PrevFwd.z * PrevFwd.z > 1e-6f)
                                           ? std::atan2(PrevFwd.x, PrevFwd.z)
                                           : 0.0f;
                const core::Quat UprightRot =
                    glm::angleAxis(UprightYaw, core::Vec3{0.0f, 1.0f, 0.0f});
                Record.LastRotation = UprightRot;
                Record.Character->SetRotation(ToJoltQuat(UprightRot));
                Record.Character->SetLinearVelocity(JPH::Vec3::sZero());

                Char->OccupiedVehicle = world::EntityId{};
                Char->OccupiedVehicleName.clear();
                Record.OccupiedVehicle = world::EntityId{};
                Char->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                Char->HorizontalSpeedMps = 0.0f;
                Char->State = CharacterMovementState::Falling;
                Record.CachedState = Char->State;
                Record.CachedGrounded = false;
                SyncCharacterPresence(Sim, Record, true);
            } else {
                const VehicleTuningParams& VehTuning =
                    State.VehicleTuning.GetProfile(Veh->TuningProfile);
                const core::WorldPos64 SeatWorldPos = VehTrans->Position.Translated(
                    VehTrans->Rotation * VehTuning.DriverSeatLocalOffset);
                const core::Quat SeatWorldRot = VehTrans->Rotation;

                // Forward driving commands from character to occupied vehicle!
                Veh->DriverEntity = Record.Entity;
                Veh->ThrottleInput = Char->VehicleThrottleInput;
                Veh->BrakeInput = Char->VehicleBrakeInput;
                Veh->SteerInput = Char->VehicleSteerInput;
                Veh->HandbrakeInput = Char->VehicleHandbrakeInput;
                Veh->HornActive = Char->VehicleHornInput;

                if (Char->State == CharacterMovementState::EnteringVehicle) {
                    Char->InteractRequested = false;
                    Char->StateTimerSec += Dt;
                    const f32 Duration = std::max(0.01f, Tuning.EnterTransitionDurationSec);
                    const f32 Alpha = std::clamp(Char->StateTimerSec / Duration, 0.0f, 1.0f);
                    const core::DVec3 Offset = SeatWorldPos.OffsetFrom(Record.TransitionStartPos) *
                                               static_cast<f64>(Alpha);
                    Record.LastPosition = Record.TransitionStartPos.Translated(Offset);
                    Record.LastRotation =
                        ShortestArcSlerp(Record.TransitionStartRot, SeatWorldRot, Alpha);
                    if (Alpha >= 1.0f) {
                        Char->State = CharacterMovementState::DrivingVehicle;
                        Char->StateTimerSec = 0.0f;
                    }
                } else {
                    Record.LastPosition = SeatWorldPos;
                    Record.LastRotation = SeatWorldRot;

                    if (Char->InteractRequested &&
                        Veh->SpeedKmh <= Tuning.MaxSafeExitVehicleSpeedKmh) {
                        Char->InteractRequested = false;

                        const core::WorldPos64 SafeExitPos = FindSafeVehicleExitPosition(
                            PhysWorld, Record.Entity, Char->OccupiedVehicle, VehTrans->Position,
                            VehTrans->Rotation, VehTuning, Tuning);

                        const core::Vec3 VehFwd = VehTrans->Rotation * core::Vec3{0.0f, 0.0f, 1.0f};
                        const f32 ExitYaw = std::atan2(VehFwd.x, VehFwd.z);
                        const core::Quat UprightRot =
                            glm::angleAxis(ExitYaw, core::Vec3{0.0f, 1.0f, 0.0f});

                        Veh->DriverEntity = world::EntityId{};
                        Veh->ThrottleInput = 0.0f;
                        Veh->BrakeInput = 0.0f;
                        Veh->SteerInput = 0.0f;
                        Veh->HandbrakeInput = true;
                        Veh->HornActive = false;
                        Veh->ParkingBrakeEngaged = true;

                        Record.TransitionStartPos = SeatWorldPos;
                        Record.TransitionStartRot = SeatWorldRot;
                        Record.TransitionTargetPos = SafeExitPos;
                        Record.TransitionTargetRot = UprightRot;
                        Record.LastPosition = SafeExitPos;
                        Record.LastRotation = UprightRot;
                        Record.Character->SetPosition(ToJoltRVec3(SafeExitPos));
                        Record.Character->SetRotation(ToJoltQuat(UprightRot));
                        Record.Character->SetLinearVelocity(JPH::Vec3::sZero());

                        Char->OccupiedVehicle = world::EntityId{};
                        Char->OccupiedVehicleName.clear();
                        Record.OccupiedVehicle = world::EntityId{};
                        Char->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                        Char->HorizontalSpeedMps = 0.0f;
                        Char->State = CharacterMovementState::ExitingVehicle;
                        Char->StateTimerSec = 0.0f;
                        Record.CachedState = Char->State;
                        Record.CachedGrounded = false;
                        SyncCharacterPresence(Sim, Record, true);
                        continue;
                    }
                    Char->InteractRequested = false;
                }

                Record.Character->SetPosition(ToJoltRVec3(Record.LastPosition));
                Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
                if (const auto* VehRb =
                        TargetWorld.TryGet<RigidBodyComponent>(Char->OccupiedVehicle)) {
                    Char->Velocity = VehRb->LinearVelocity;
                } else {
                    Char->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                }
                Char->HorizontalSpeedMps = 0.0f;
                Char->IsGrounded = false;
                Record.CachedState = Char->State;
                Record.CachedGrounded = false;
                continue;
            }
        }

        // 2. Complete ExitingVehicle blend timer -> Grounded/Falling.
        if (Char->State == CharacterMovementState::ExitingVehicle) {
            Char->InteractRequested = false;
            Char->StateTimerSec += Dt;
            const f32 Duration = std::max(0.01f, Tuning.ExitTransitionDurationSec);
            if (Char->StateTimerSec >= Duration) {
                Char->State = CharacterMovementState::Grounded;
                Char->StateTimerSec = 0.0f;
            }
        }

        // 3. Check On-Foot InteractRequested -> Enter closest unoccupied vehicle within radius!
        if (Char->InteractRequested) {
            Char->InteractRequested = false;
            const f64 MaxRadSq = static_cast<f64>(Tuning.EnterVehicleMaxRadiusM) *
                                 static_cast<f64>(Tuning.EnterVehicleMaxRadiusM);
            f64 BestDistSq = MaxRadSq;
            world::EntityId BestVeh{};

            TargetWorld.EachDeterministic<world::TransformComponent, VehicleComponent>(
                [&](world::EntityId VehEnt, const world::TransformComponent& VehTrans,
                    const VehicleComponent& CandidateVeh) {
                    if (!CandidateVeh.Enabled) {
                        return;
                    }
                    if (CandidateVeh.DriverEntity.IsValid() &&
                        TargetWorld.IsAlive(CandidateVeh.DriverEntity)) {
                        if (const auto* OccChar = TargetWorld.TryGet<CharacterControllerComponent>(
                                CandidateVeh.DriverEntity);
                            OccChar != nullptr && OccChar->Enabled && OccChar->IsInVehicle() &&
                            OccChar->OccupiedVehicle == VehEnt) {
                            return;
                        }
                    }
                    const f64 DistSq = VehTrans.Position.DistanceSquaredTo(Record.LastPosition);
                    if (DistSq <= BestDistSq) {
                        BestDistSq = DistSq;
                        BestVeh = VehEnt;
                    }
                });

            if (BestVeh.IsValid()) {
                if (auto* ClaimedVeh = TargetWorld.TryGet<VehicleComponent>(BestVeh)) {
                    ClaimedVeh->DriverEntity = Record.Entity;
                    ClaimedVeh->ParkingBrakeEngaged = false;
                    ClaimedVeh->HandbrakeInput = false;
                }
                Char->OccupiedVehicle = BestVeh;
                Record.OccupiedVehicle = BestVeh;
                if (const auto* NameComp = TargetWorld.TryGet<world::NameComponent>(BestVeh)) {
                    Char->OccupiedVehicleName = NameComp->Name;
                } else {
                    Char->OccupiedVehicleName.clear();
                }
                Record.TransitionStartPos = Record.LastPosition;
                Record.TransitionStartRot = Record.LastRotation;
                Record.Character->SetLinearVelocity(JPH::Vec3::sZero());
                Char->State = CharacterMovementState::EnteringVehicle;
                Char->StateTimerSec = 0.0f;
                Char->Velocity = core::Vec3{0.0f, 0.0f, 0.0f};
                Char->HorizontalSpeedMps = 0.0f;
                Record.CachedState = Char->State;
                Record.CachedGrounded = false;
                SyncCharacterPresence(Sim, Record, false);
                continue;
            }
        }

        // 4. On-Foot JPH::CharacterVirtual locomotion, stance, coyote/jump, and stair climb.
        SyncCharacterPresence(Sim, Record, true);
        const QueryBodyExclusionFilter BodyFilter(Record.Character->GetInnerBodyID(), JPH::BodyID{},
                                                  true, &Sim.JoltSystem.GetBodyLockInterface());

        Record.Character->UpdateGroundVelocity();
        const JPH::CharacterBase::EGroundState GroundState = Record.Character->GetGroundState();
        const bool OnSupportedGround = (GroundState == JPH::CharacterBase::EGroundState::OnGround);

        SurfaceType GroundSurf = SurfaceType::Default;
        if (OnSupportedGround) {
            GroundSurf = ExtractMaterialSurface(Record.Character->GetGroundMaterial());
            Record.CoyoteTimerSec = Tuning.CoyoteTimeSec;
        } else {
            Record.CoyoteTimerSec = std::max(0.0f, Record.CoyoteTimerSec - Dt);
        }

        if (Char->JumpRequested) {
            Record.JumpBufferTimerSec = Tuning.JumpBufferTimeSec;
            Char->JumpRequested = false;
        } else {
            Record.JumpBufferTimerSec = std::max(0.0f, Record.JumpBufferTimerSec - Dt);
        }

        // Stance shape switch (Standing <-> Crouching) with overhead clearance check on stand-up.
        const bool WantsCrouch = Char->CrouchHeld && OnSupportedGround;
        if (WantsCrouch != Record.UsingCrouchShape) {
            const JPH::Shape* DesiredShape =
                WantsCrouch ? Record.CrouchingShape.GetPtr() : Record.StandingShape.GetPtr();
            if (Record.Character->SetShape(DesiredShape, 0.02f, JPH::BroadPhaseLayerFilter{},
                                           ObjFilter, BodyFilter, JPH::ShapeFilter{},
                                           *Sim.TempAllocator)) {
                Record.UsingCrouchShape = WantsCrouch;
                SyncCharacterPresence(Sim, Record, true);
            }
        }

        // Camera-relative XZ movement basis (+Z forward at Yaw=0, -X screen-right in RH +Y up).
        const core::Vec3 FwdBasis{std::sin(Char->ReferenceYawRad), 0.0f,
                                  std::cos(Char->ReferenceYawRad)};
        const core::Vec3 RightBasis{-std::cos(Char->ReferenceYawRad), 0.0f,
                                    std::sin(Char->ReferenceYawRad)};
        core::Vec3 MoveDir = RightBasis * Char->MoveInput.x + FwdBasis * Char->MoveInput.y;
        const f32 InputMag = glm::length(MoveDir);
        const f32 ClampedMag = std::clamp(InputMag, 0.0f, 1.0f);
        if (InputMag > 1e-4f) {
            MoveDir /= InputMag;
        } else {
            MoveDir = core::Vec3{0.0f, 0.0f, 0.0f};
        }

        f32 TargetSpeed = Tuning.WalkSpeedMps;
        if (Record.UsingCrouchShape) {
            TargetSpeed = Tuning.CrouchSpeedMps;
        } else if (Char->SprintHeld) {
            TargetSpeed = Tuning.SprintSpeedMps;
        }
        const core::Vec3 DesiredHorizVel = MoveDir * (TargetSpeed * ClampedMag);

        const core::Vec3 PrevVel = FromJoltVec3(Record.Character->GetLinearVelocity());
        const core::Vec3 GroundVel = OnSupportedGround
                                         ? FromJoltVec3(Record.Character->GetGroundVelocity())
                                         : core::Vec3{0.0f, 0.0f, 0.0f};
        core::Vec3 RelHoriz{PrevVel.x - GroundVel.x, 0.0f, PrevVel.z - GroundVel.z};

        const f32 SurfaceTraction =
            OnSupportedGround
                ? std::clamp(State.Surfaces.Get(GroundSurf).TireGripMultiplier, 0.15f, 1.5f)
                : 1.0f;
        const f32 AccelRate = OnSupportedGround
                                  ? ((ClampedMag > 0.01f ? Tuning.GroundAccelerationMps2
                                                         : Tuning.GroundDecelerationMps2) *
                                     SurfaceTraction)
                                  : Tuning.AirControlAccelerationMps2;

        const core::Vec3 HorizDelta = DesiredHorizVel - RelHoriz;
        const f32 HorizDeltaLen = glm::length(HorizDelta);
        const f32 MaxStepVel = AccelRate * Dt;
        if (HorizDeltaLen <= MaxStepVel || HorizDeltaLen <= 1e-5f) {
            RelHoriz = DesiredHorizVel;
        } else {
            RelHoriz += (HorizDelta / HorizDeltaLen) * MaxStepVel;
        }

        const core::Vec3 EffectiveGravity = State.Config.Gravity * Tuning.GravityScale;
        f32 NextVerticalVel = OnSupportedGround ? GroundVel.y : PrevVel.y;

        bool DidJump = false;
        if (Record.JumpBufferTimerSec > 0.0f && Record.CoyoteTimerSec > 0.0f &&
            !Record.UsingCrouchShape) {
            NextVerticalVel = GroundVel.y + Tuning.JumpVelocityMps;
            Record.JumpBufferTimerSec = 0.0f;
            Record.CoyoteTimerSec = 0.0f;
            DidJump = true;
        } else {
            NextVerticalVel += EffectiveGravity.y * Dt;
        }

        JPH::Vec3 CombinedVel = ToJoltVec3(
            core::Vec3{GroundVel.x + RelHoriz.x, NextVerticalVel, GroundVel.z + RelHoriz.z});
        if (Record.Character->GetGroundState() == JPH::CharacterBase::EGroundState::OnSteepGround) {
            CombinedVel = Record.Character->CancelVelocityTowardsSteepSlopes(CombinedVel);
        }
        Record.Character->SetLinearVelocity(CombinedVel);

        JPH::CharacterVirtual::ExtendedUpdateSettings ExtSettings{};
        ExtSettings.mStickToFloorStepDown =
            DidJump ? JPH::Vec3::sZero() : JPH::Vec3(0.0f, -Tuning.StickToFloorStepDownM, 0.0f);
        ExtSettings.mWalkStairsStepUp = JPH::Vec3(0.0f, Tuning.MaxStepHeightM, 0.0f);

        Record.Character->ExtendedUpdate(Dt, ToJoltVec3(EffectiveGravity), ExtSettings,
                                         JPH::BroadPhaseLayerFilter{}, ObjFilter, BodyFilter,
                                         JPH::ShapeFilter{}, *Sim.TempAllocator);

        // Smooth character facing rotation toward horizontal movement direction.
        if (ClampedMag > 0.05f) {
            const f32 DesiredYaw = std::atan2(MoveDir.x, MoveDir.z);
            const core::Quat TargetRot = glm::angleAxis(DesiredYaw, core::Vec3{0.0f, 1.0f, 0.0f});
            const f32 MaxTurnStep = std::clamp(
                glm::radians(Tuning.TurnSpeedDegPerSec) * Dt / glm::pi<f32>(), 0.0f, 1.0f);
            Record.LastRotation = ShortestArcSlerp(Record.LastRotation, TargetRot,
                                                   std::min(1.0f, MaxTurnStep * 3.0f));
            Record.Character->SetRotation(ToJoltQuat(Record.LastRotation));
        }

        Record.LastPosition = FromJoltRVec3(Record.Character->GetPosition());

        const bool PostGrounded =
            (Record.Character->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround);
        const core::Vec3 SolvedVel = FromJoltVec3(Record.Character->GetLinearVelocity());
        Char->Velocity = SolvedVel;
        Char->HorizontalSpeedMps = std::sqrt(SolvedVel.x * SolvedVel.x + SolvedVel.z * SolvedVel.z);
        Char->IsGrounded = PostGrounded;
        Char->GroundSurface = PostGrounded
                                  ? ExtractMaterialSurface(Record.Character->GetGroundMaterial())
                                  : SurfaceType::Default;

        if (Char->State != CharacterMovementState::ExitingVehicle) {
            if (DidJump || (!PostGrounded && SolvedVel.y > 0.25f)) {
                Char->State = CharacterMovementState::Jumping;
            } else if (!PostGrounded) {
                Char->State = CharacterMovementState::Falling;
            } else if (Record.UsingCrouchShape) {
                Char->State = CharacterMovementState::Crouching;
            } else {
                Char->State = CharacterMovementState::Grounded;
            }
        }
        Record.CachedState = Char->State;
        Record.CachedGrounded = Char->IsGrounded;
    }
}

void SyncCharactersToWorld(PhysicsWorld::ImplState& State, JoltSimulationState& Sim,
                           world::World& TargetWorld) {
    if (Sim.CharactersByEntity.empty()) {
        return;
    }

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        TrackedCharacterRecord& Record = *Sim.CharactersByEntity.at(Key);
        if (!TargetWorld.IsAlive(Record.Entity)) {
            continue;
        }
        if (const auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Record.Entity)) {
            if (Char->State == CharacterMovementState::DrivingVehicle &&
                TargetWorld.IsAlive(Char->OccupiedVehicle)) {
                const auto* VehTrans =
                    TargetWorld.TryGet<world::TransformComponent>(Char->OccupiedVehicle);
                const auto* Veh = TargetWorld.TryGet<VehicleComponent>(Char->OccupiedVehicle);
                if (VehTrans != nullptr && Veh != nullptr) {
                    const VehicleTuningParams& VehTuning =
                        State.VehicleTuning.GetProfile(Veh->TuningProfile);
                    Record.LastPosition = VehTrans->Position.Translated(
                        VehTrans->Rotation * VehTuning.DriverSeatLocalOffset);
                    Record.LastRotation = VehTrans->Rotation;
                }
            }
        }
        if (auto* Trans = TargetWorld.TryGet<world::TransformComponent>(Record.Entity)) {
            Trans->Position = Record.LastPosition;
            Trans->Rotation = Record.LastRotation;
        }
        if (auto BodyIt = Sim.BodiesByEntity.find(Key); BodyIt != Sim.BodiesByEntity.end()) {
            BodyIt->second.LastPosition = Record.LastPosition;
            BodyIt->second.LastRotation = Record.LastRotation;
        }
    }
}

void EmitCharacterDebugDraw(const JoltSimulationState& Sim, const world::World& TargetWorld,
                            world::DebugDrawBuffer& OutDebugDraw,
                            const core::WorldPos64& ViewOrigin,
                            const PhysicsDebugDrawSettings& Settings) {
    if (!Settings.DrawColliders && !Settings.DrawVelocities) {
        return;
    }
    const f64 MaxDistSq = Settings.MaxDistance * Settings.MaxDistance;

    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedCharacterRecord& Rec = *Sim.CharactersByEntity.at(Key);
        if (Rec.LastPosition.DistanceSquaredTo(ViewOrigin) > MaxDistSq) {
            continue;
        }
        const auto* Char = TargetWorld.TryGet<CharacterControllerComponent>(Rec.Entity);
        if (Char == nullptr || Char->IsInVehicle()) {
            continue;
        }
        const f32 Rad = Rec.ActiveTuning.CapsuleRadiusM;
        const f32 HalfH = Rec.UsingCrouchShape ? Rec.ActiveTuning.CrouchCapsuleHalfHeightM
                                               : Rec.ActiveTuning.StandingCapsuleHalfHeightM;
        const core::WorldPos64 Bot = Rec.LastPosition.Translated(core::Vec3{0.0f, Rad, 0.0f});
        const core::WorldPos64 Top =
            Rec.LastPosition.Translated(core::Vec3{0.0f, Rad + 2.0f * HalfH, 0.0f});

        if (Settings.DrawColliders) {
            const core::Vec4 Color = Char->IsGrounded ? core::Vec4{0.30f, 1.0f, 0.55f, 1.0f}
                                                      : core::Vec4{1.0f, 0.65f, 0.20f, 1.0f};
            OutDebugDraw.AddWireSphere(Bot, Rad, Color, 10, true, 1);
            OutDebugDraw.AddWireSphere(Top, Rad, Color, 10, true, 1);
            OutDebugDraw.AddLine(Bot, Top, Color, true, 1);
        }
        if (Settings.DrawVelocities && glm::dot(Char->Velocity, Char->Velocity) > 0.01f) {
            const core::WorldPos64 Mid =
                Rec.LastPosition.Translated(core::Vec3{0.0f, Rad + HalfH, 0.0f});
            OutDebugDraw.AddLine(Mid, Mid.Translated(Char->Velocity * 0.25f),
                                 core::Vec4{1.0f, 0.40f, 0.15f, 1.0f}, true, 1);
        }
    }
}

nlohmann::json InspectCharacters(const JoltSimulationState& Sim,
                                 const world::World* OptionalWorld) {
    nlohmann::json Arr = nlohmann::json::array();
    std::vector<u64> SortedKeys;
    SortedKeys.reserve(Sim.CharactersByEntity.size());
    for (const auto& [Key, _] : Sim.CharactersByEntity) {
        SortedKeys.push_back(Key);
    }
    std::ranges::sort(SortedKeys);

    for (const u64 Key : SortedKeys) {
        const TrackedCharacterRecord& Rec = *Sim.CharactersByEntity.at(Key);
        const char* StateStr = CharacterMovementStateToString(Rec.CachedState);
        bool Grounded = Rec.CachedGrounded;
        if (OptionalWorld != nullptr) {
            if (const auto* Char =
                    OptionalWorld->TryGet<CharacterControllerComponent>(Rec.Entity)) {
                StateStr = CharacterMovementStateToString(Char->State);
                Grounded = Char->IsGrounded;
            }
        }
        Arr.push_back({
            {"entity_index", Rec.Entity.Index},
            {"profile", Rec.ProfileName},
            {"state", StateStr},
            {"grounded", Grounded},
        });
    }
    return Arr;
}

}  // namespace plana::physics
