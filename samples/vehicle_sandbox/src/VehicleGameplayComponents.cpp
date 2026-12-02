#include "plana/samples/vehicle_sandbox/VehicleGameplayComponents.h"

#include <algorithm>
#include <array>
#include <format>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"

namespace plana::samples::vehicle_sandbox {

namespace {

[[nodiscard]] std::span<const core::EnumEntry> GetVehicleOccupantStateEnumEntries() {
    static const std::array<core::EnumEntry, 4> Entries = {{
        {.Name = "OnFoot", .Value = static_cast<i64>(VehicleOccupantState::OnFoot)},
        {.Name = "Entering", .Value = static_cast<i64>(VehicleOccupantState::Entering)},
        {.Name = "Driving", .Value = static_cast<i64>(VehicleOccupantState::Driving)},
        {.Name = "Exiting", .Value = static_cast<i64>(VehicleOccupantState::Exiting)},
    }};
    return Entries;
}

}  // namespace

const char* VehicleOccupantStateToString(VehicleOccupantState State) noexcept {
    switch (State) {
        case VehicleOccupantState::OnFoot:
            return "OnFoot";
        case VehicleOccupantState::Entering:
            return "Entering";
        case VehicleOccupantState::Driving:
            return "Driving";
        case VehicleOccupantState::Exiting:
            return "Exiting";
        default:
            return "Unknown";
    }
}

const core::TypeDescriptor& VehicleGameplayTuningParams::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleGameplayTuningParams>(
            "VehicleGameplayTuningParams",
            "Content-layer vehicle enter/exit, arcade handling assist, and seat/steering-wheel tuning."
        )
            .Field(
                "EnterVehicleMaxRadiusM",
                "EnterVehicleMaxRadiusM",
                &VehicleGameplayTuningParams::EnterVehicleMaxRadiusM
            )
            .Field(
                "EnterTransitionDurationSec",
                "EnterTransitionDurationSec",
                &VehicleGameplayTuningParams::EnterTransitionDurationSec
            )
            .Field(
                "ExitTransitionDurationSec",
                "ExitTransitionDurationSec",
                &VehicleGameplayTuningParams::ExitTransitionDurationSec
            )
            .Field(
                "MaxSafeExitVehicleSpeedKmh",
                "MaxSafeExitVehicleSpeedKmh",
                &VehicleGameplayTuningParams::MaxSafeExitVehicleSpeedKmh
            )
            .Field("TopSpeedKmh", "TopSpeedKmh", &VehicleGameplayTuningParams::TopSpeedKmh)
            .Field("ReverseTopSpeedKmh", "ReverseTopSpeedKmh", &VehicleGameplayTuningParams::ReverseTopSpeedKmh)
            .Field("ArcadeDriveAccelMps2", "ArcadeDriveAccelMps2", &VehicleGameplayTuningParams::ArcadeDriveAccelMps2)
            .Field("ArcadeBrakeDecelMps2", "ArcadeBrakeDecelMps2", &VehicleGameplayTuningParams::ArcadeBrakeDecelMps2)
            .Field("CoastDecelMps2", "CoastDecelMps2", &VehicleGameplayTuningParams::CoastDecelMps2)
            .Field("ArcadeTurnAssist", "ArcadeTurnAssist", &VehicleGameplayTuningParams::ArcadeTurnAssist)
            .Field(
                "ArcadeLateralGripDamping",
                "ArcadeLateralGripDamping",
                &VehicleGameplayTuningParams::ArcadeLateralGripDamping
            )
            .Field("YawStabilityDamping", "YawStabilityDamping", &VehicleGameplayTuningParams::YawStabilityDamping)
            .Field(
                "DriverSeatLocalOffset",
                "DriverSeatLocalOffset",
                &VehicleGameplayTuningParams::DriverSeatLocalOffset
            )
            .Field("LeftExitLocalOffset", "LeftExitLocalOffset", &VehicleGameplayTuningParams::LeftExitLocalOffset)
            .Field("RightExitLocalOffset", "RightExitLocalOffset", &VehicleGameplayTuningParams::RightExitLocalOffset)
            .Field("TopExitLocalOffset", "TopExitLocalOffset", &VehicleGameplayTuningParams::TopExitLocalOffset)
            .Field(
                "SteeringWheelLocalCenter",
                "SteeringWheelLocalCenter",
                &VehicleGameplayTuningParams::SteeringWheelLocalCenter
            )
            .Field("SteeringWheelRadiusM", "SteeringWheelRadiusM", &VehicleGameplayTuningParams::SteeringWheelRadiusM)
            .Field(
                "SteeringWheelMaxSpinDeg",
                "SteeringWheelMaxSpinDeg",
                &VehicleGameplayTuningParams::SteeringWheelMaxSpinDeg
            )
            .Field("SteeringWheelTiltDeg", "SteeringWheelTiltDeg", &VehicleGameplayTuningParams::SteeringWheelTiltDeg)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleOccupantComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    constexpr core::FieldFlags CommandFlags = core::FieldFlags::Inspectable | core::FieldFlags::LiveTunable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleOccupantComponent>(
            "VehicleOccupant",
            "Content-layer vehicle enter/drive/exit state machine for characters."
        )
            .Field("enabled", "Enabled", &VehicleOccupantComponent::Enabled)
            .Field("gameplay_tuning_profile", "GameplayTuningProfile", &VehicleOccupantComponent::GameplayTuningProfile)
            .Field(
                "interact_requested",
                "InteractRequested",
                &VehicleOccupantComponent::InteractRequested,
                CommandFlags
            )
            .EnumField(
                "state",
                "State",
                &VehicleOccupantComponent::State,
                GetVehicleOccupantStateEnumEntries(),
                TelemetryFlags
            )
            .Field(
                "occupied_vehicle_name",
                "OccupiedVehicleName",
                &VehicleOccupantComponent::OccupiedVehicleName,
                TelemetryFlags
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& VehicleGameplayComponent::DescribeType() {
    constexpr core::FieldFlags TelemetryFlags = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<VehicleGameplayComponent>(
            "VehicleGameplay",
            "Content-layer vehicle seat/arcade-assist gameplay attachment."
        )
            .Field("enabled", "Enabled", &VehicleGameplayComponent::Enabled)
            .Field("gameplay_tuning_profile", "GameplayTuningProfile", &VehicleGameplayComponent::GameplayTuningProfile)
            .Field("enable_arcade_assist", "EnableArcadeAssist", &VehicleGameplayComponent::EnableArcadeAssist)
            .Field("horn_active", "HornActive", &VehicleGameplayComponent::HornActive, TelemetryFlags)
            .Build();
    return Descriptor;
}

VehicleGameplayTuningStore::VehicleGameplayTuningStore() {
    ResetDefaults();
}

void VehicleGameplayTuningStore::ResetDefaults() {
    DefaultProfileName = "sports_coupe";
    Profiles.clear();

    VehicleGameplayTuningParams Coupe{};
    Profiles.emplace("sports_coupe", Coupe);

    VehicleGameplayTuningParams Suv{};
    Suv.TopSpeedKmh = 138.0f;
    Suv.ReverseTopSpeedKmh = 42.0f;
    Suv.ArcadeDriveAccelMps2 = 7.8f;
    Suv.ArcadeBrakeDecelMps2 = 12.5f;
    Suv.CoastDecelMps2 = 4.6f;
    Profiles.emplace("offroad_suv", Suv);

    FallbackProfile = Coupe;
    ++Revision;
}

const VehicleGameplayTuningParams& VehicleGameplayTuningStore::GetProfile(std::string_view ProfileName) const {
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

bool VehicleGameplayTuningStore::HasProfile(std::string_view ProfileName) const {
    return Profiles.find(std::string(ProfileName)) != Profiles.end();
}

void VehicleGameplayTuningStore::SetProfile(std::string ProfileName, const VehicleGameplayTuningParams& Params) {
    Profiles[std::move(ProfileName)] = Params;
    ++Revision;
}

nlohmann::json VehicleGameplayTuningStore::ToJson() const {
    std::vector<std::string> SortedNames;
    SortedNames.reserve(Profiles.size());
    for (const auto& [Name, _] : Profiles) {
        SortedNames.push_back(Name);
    }
    std::ranges::sort(SortedNames);

    nlohmann::json ProfilesJson = nlohmann::json::object();
    for (const std::string& Name : SortedNames) {
        ProfilesJson[Name] = VehicleGameplayTuningParams::DescribeType().SerializeToJson(&Profiles.at(Name));
    }
    return nlohmann::json{
        {"schema_version", 1},
        {"default_profile", DefaultProfileName},
        {"profiles", std::move(ProfilesJson)},
    };
}

bool VehicleGameplayTuningStore::LoadFromJson(const nlohmann::json& RootJson, std::string& OutError) {
    if (!RootJson.is_object()) {
        OutError = "vehicle_gameplay_tuning root must be a JSON object";
        return false;
    }
    VehicleGameplayTuningStore Staged = *this;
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

bool VehicleGameplayTuningStore::PatchFromJson(const nlohmann::json& PatchJson, std::string& OutError) {
    if (!PatchJson.is_object()) {
        OutError = "vehicle_gameplay_tuning patch must be a JSON object";
        return false;
    }

    auto Validate = [&](const VehicleGameplayTuningParams& P) -> bool {
        if (P.TopSpeedKmh < 5.0f || P.ReverseTopSpeedKmh < 2.0f || P.SteeringWheelRadiusM <= 0.02f ||
            P.EnterVehicleMaxRadiusM <= 0.1f) {
            OutError = "vehicle_gameplay_tuning constraints violated";
            return false;
        }
        return true;
    };

    std::string NextDefault = DefaultProfileName;
    auto NextProfiles = Profiles;
    const bool HasEnvelope =
        PatchJson.contains("schema_version") || PatchJson.contains("default_profile") || PatchJson.contains("profiles");

    if (HasEnvelope) {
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
                    VehicleGameplayTuningParams Base = FallbackProfile;
                    if (const auto Existing = NextProfiles.find(ProfName); Existing != NextProfiles.end()) {
                        Base = Existing->second;
                    }
                    if (!VehicleGameplayTuningParams::DescribeType().PatchFromJson(&Base, ProfPatch, OutError) ||
                        !Validate(Base)) {
                        return false;
                    }
                    NextProfiles[ProfName] = Base;
                }
            } else {
                OutError = std::format("unknown vehicle_gameplay_tuning key '{}'", Key);
                return false;
            }
        }
    } else {
        VehicleGameplayTuningParams Base = GetProfile(NextDefault);
        if (!VehicleGameplayTuningParams::DescribeType().PatchFromJson(&Base, PatchJson, OutError) || !Validate(Base)) {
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

bool VehicleGameplayTuningStore::LoadFromFile(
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

bool VehicleGameplayTuningStore::SaveToFile(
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

nlohmann::json VehicleGameplayTuningStore::Inspect() const {
    return nlohmann::json{
        {"revision", Revision},
        {"default_profile", DefaultProfileName},
        {"profile_count", Profiles.size()},
        {"config", ToJson()},
    };
}

}  // namespace plana::samples::vehicle_sandbox
