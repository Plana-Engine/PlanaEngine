#!/usr/bin/env python3
"""One-time rename of JSON keys for AGENTS.md rule `json-keys-from-names` (December 2026).

Tuning keys moved from PascalCase to snake_case (toon nested fields now carry their member path, e.g.
RampSkinDeepThreshold -> ramp_skin_deep_shadow_threshold), and the Timeline component's clip / camera_clip /
audio became clip_path / camera_clip_path / audio_path. Committed content was migrated in the same change; run
this on files that are not committed (content/local/, saved tuning files):

    python3 scripts/migrate_json_keys_2026_12.py content/local
    python3 scripts/migrate_json_keys_2026_12.py path/to/file.scene.json

Files are rewritten in the canonical layout only when a key changed. Delete this script once nobody needs it.
"""

from __future__ import annotations

import json
import sys
from pathlib import Path

sys.dont_write_bytecode = True
sys.path.insert(0, str(Path(__file__).resolve().parent))
from format_json import to_canonical_text  # noqa: E402

TUNING_KEYS = {
    "AeroDownforceCoeff": "aero_downforce_coeff",
    "AeroDragCoeff": "aero_drag_coeff",
    "AirControlAccelerationMps2": "air_control_acceleration_mps2",
    "AllWheelFrontTorqueSplit": "all_wheel_front_torque_split",
    "AmbientRadiance": "ambient_radiance",
    "AmbientScale": "shading_ambient_scale",
    "AngularDamping": "angular_damping",
    "Anisotropy": "anisotropy",
    "AoEnabled": "ao_enabled",
    "AoFalloffRange": "ao_falloff_range",
    "AoPower": "ao_power",
    "AoRadiusM": "ao_radius_m",
    "AoSliceCount": "ao_slice_count",
    "AoStepsPerSlice": "ao_steps_per_slice",
    "ArcadeBrakeDecelMps2": "arcade_brake_decel_mps2",
    "ArcadeDriveAccelMps2": "arcade_drive_accel_mps2",
    "ArcadeLateralGripDamping": "arcade_lateral_grip_damping",
    "ArcadeTurnAssist": "arcade_turn_assist",
    "ArmLengthM": "arm_length_m",
    "AutoAlignMinSpeedKmh": "auto_align_min_speed_kmh",
    "AutoAlignStrength": "auto_align_strength",
    "BaseFovDeg": "base_fov_deg",
    "BeamMaxLights": "beam_max_lights",
    "BeamMethod": "beam_method",
    "BeamSteps": "beam_steps",
    "BloomEnabled": "bloom_enabled",
    "BloomIntensity": "bloom_intensity",
    "BloomMipCount": "bloom_mip_count",
    "BloomScatter": "bloom_scatter",
    "BloomSoftKnee": "bloom_soft_knee",
    "BloomThreshold": "bloom_threshold",
    "CapsuleRadiusM": "capsule_radius_m",
    "CenterOfMassOffset": "center_of_mass_offset",
    "CharacterMassKg": "character_mass_kg",
    "ChassisHalfExtents": "chassis_half_extents",
    "ChassisMassKg": "chassis_mass_kg",
    "ChassisShapeLocalOffset": "chassis_shape_local_offset",
    "ClutchReleaseTimeSec": "clutch_release_time_sec",
    "ClutchStrength": "clutch_strength",
    "CoastDecelMps2": "coast_decel_mps2",
    "CollisionPullInRate": "collision_pull_in_rate",
    "CollisionRecoverRate": "collision_recover_rate",
    "ColorGradingEnabled": "color_grading_enabled",
    "ContactUpwardPopImpulseNs": "contact_upward_pop_impulse_ns",
    "Contrast": "contrast",
    "CoyoteTimeSec": "coyote_time_sec",
    "CrouchCapsuleHalfHeightM": "crouch_capsule_half_height_m",
    "CrouchSpeedMps": "crouch_speed_mps",
    "DifferentialRatio": "differential_ratio",
    "DirectLightScale": "shading_direct_light_scale",
    "DofEnabled": "dof_enabled",
    "DofMaxCocRadiusPixels": "dof_max_coc_radius_pixels",
    "DriftMinSpeedKmh": "drift_min_speed_kmh",
    "DriftSlipAngleThresholdDeg": "drift_slip_angle_threshold_deg",
    "DriveType": "drive_type",
    "DriverSeatLocalOffset": "driver_seat_local_offset",
    "ElbowMaxBendDeg": "elbow_max_bend_deg",
    "EngineDamping": "engine_damping",
    "EngineInertia": "engine_inertia",
    "EnterTransitionDurationSec": "enter_transition_duration_sec",
    "EnterVehicleMaxRadiusM": "enter_vehicle_max_radius_m",
    "ExitTransitionDurationSec": "exit_transition_duration_sec",
    "EyeHighlightExponent": "shading_eye_highlight_exponent",
    "EyeHighlightStrength": "shading_eye_highlight_strength",
    "EyeParallaxDepth": "shading_eye_parallax_depth",
    "FaceCenterHeightM": "shading_face_center_height_m",
    "FaceRadiusM": "shading_face_radius_m",
    "FaceSdfSoftness": "shading_face_sdf_softness",
    "FaceSphericalNormalBlend": "shading_face_spherical_normal_blend",
    "FallbackGroundOffsetM": "fallback_ground_offset_m",
    "FogAlbedo": "fog_albedo",
    "FogDensity": "fog_density",
    "FogEnabled": "fog_enabled",
    "ForwardGearRatios": "forward_gear_ratios",
    "FovBlendRate": "fov_blend_rate",
    "FovReferenceSpeedKmh": "fov_reference_speed_kmh",
    "Friction": "friction",
    "FrontAntiRollStiffness": "front_anti_roll_stiffness",
    "FrontBrakeTorqueNm": "front_brake_torque_nm",
    "FrontLateralGrip": "front_lateral_grip",
    "FrontLongitudinalGrip": "front_longitudinal_grip",
    "FrontSpringDamping": "front_spring_damping",
    "FrontSpringFrequencyHz": "front_spring_frequency_hz",
    "FroxelSlices": "froxel_slices",
    "FroxelTileSizePixels": "froxel_tile_size_pixels",
    "GearSwitchLatencySec": "gear_switch_latency_sec",
    "GearSwitchTimeSec": "gear_switch_time_sec",
    "GetUpDurationSec": "get_up_duration_sec",
    "GravityScale": "gravity_scale",
    "GroundAccelerationMps2": "ground_acceleration_mps2",
    "GroundDecelerationMps2": "ground_deceleration_mps2",
    "HairSecondaryExponent": "shading_hair_secondary_exponent",
    "HairSecondaryShift": "shading_hair_secondary_shift",
    "HairSecondaryStrength": "shading_hair_secondary_strength",
    "HairShadowEnabled": "shading_hair_shadow_enabled",
    "HairShadowMaxDepthM": "shading_hair_shadow_max_depth_m",
    "HairShadowOffsetPixels": "shading_hair_shadow_offset_pixels",
    "HairShadowStrength": "shading_hair_shadow_strength",
    "HairSpecularExponent": "shading_hair_specular_exponent",
    "HairSpecularShift": "shading_hair_specular_shift",
    "HairSpecularStrength": "shading_hair_specular_strength",
    "HandbrakeRearLateralGripMultiplier": "handbrake_rear_lateral_grip_multiplier",
    "HandbrakeTorqueNm": "handbrake_torque_nm",
    "HeadRadiusM": "head_radius_m",
    "HeightFogBaseY": "height_fog_base_y",
    "HeightFogDensity": "height_fog_density",
    "HeightFogFalloff": "height_fog_falloff",
    "HighSpeedSteerAngleDeg": "high_speed_steer_angle_deg",
    "HighSpeedSteerThresholdKmh": "high_speed_steer_threshold_kmh",
    "HighlightTint": "highlight_tint",
    "HingeFrictionScale": "hinge_friction_scale",
    "HingeMinAngleDeg": "hinge_min_angle_deg",
    "HipConeDeg": "hip_cone_deg",
    "HipTwistDeg": "hip_twist_deg",
    "IblFlatten": "shading_ibl_flatten",
    "ImpactImpulseThresholdNs": "impact_impulse_threshold_ns",
    "ImpactSpeedThresholdMps": "impact_speed_threshold_mps",
    "IndirectCameraPull": "shading_indirect_camera_pull",
    "IndirectHeadSpherical": "shading_indirect_head_spherical",
    "IndirectMaxSaturation": "shading_indirect_max_saturation",
    "IndirectMaxValueRatio": "shading_indirect_max_value_ratio",
    "IndirectMinValueRatio": "shading_indirect_min_value_ratio",
    "IndirectSkinSaturation": "shading_indirect_skin_saturation",
    "JointMaxFrictionTorqueNm": "joint_max_friction_torque_nm",
    "JumpBufferTimeSec": "jump_buffer_time_sec",
    "JumpVelocityMps": "jump_velocity_mps",
    "KneeMaxBendDeg": "knee_max_bend_deg",
    "LeftExitLocalOffset": "left_exit_local_offset",
    "LightMax": "shading_light_max",
    "LimitedSlipRatio": "limited_slip_ratio",
    "LinearDamping": "linear_damping",
    "LocalLightScatterScale": "local_light_scatter_scale",
    "LookAheadPerMps": "look_ahead_per_mps",
    "LookSensitivityDegPerUnit": "look_sensitivity_deg_per_unit",
    "LowerArmRadiusM": "lower_arm_radius_m",
    "LowerLegRadiusM": "lower_leg_radius_m",
    "LutPath": "lut_path",
    "LutStrength": "lut_strength",
    "ManualLookCooldownSec": "manual_look_cooldown_sec",
    "MatCapStrength": "shading_mat_cap_strength",
    "MaxDistanceM": "max_distance_m",
    "MaxEngineRpm": "max_engine_rpm",
    "MaxEngineTorqueNm": "max_engine_torque_nm",
    "MaxPitchRollAngleDeg": "max_pitch_roll_angle_deg",
    "MaxPushStrengthN": "max_push_strength_n",
    "MaxSafeExitVehicleSpeedKmh": "max_safe_exit_vehicle_speed_kmh",
    "MaxSlopeAngleDeg": "max_slope_angle_deg",
    "MaxSpeedFovDeg": "max_speed_fov_deg",
    "MaxSteerAngleDeg": "max_steer_angle_deg",
    "MaxStepHeightM": "max_step_height_m",
    "MidHighlightPivot": "mid_highlight_pivot",
    "MidtoneTint": "midtone_tint",
    "MinActiveDurationSec": "min_active_duration_sec",
    "MinEngineRpm": "min_engine_rpm",
    "MinShadowLight": "shading_min_shadow_light",
    "MinWallClearanceDistM": "min_wall_clearance_dist_m",
    "NeckConeDeg": "neck_cone_deg",
    "NeckTwistDeg": "neck_twist_deg",
    "OutlineDarkTint": "shading_outline_dark_tint",
    "OutlineDepthBias": "shading_outline_depth_bias",
    "OutlineEnabled": "shading_outline_enabled",
    "OutlineFadeEndM": "shading_outline_fade_end_m",
    "OutlineFadeStartM": "shading_outline_fade_start_m",
    "OutlineMaxWidthM": "shading_outline_max_width_m",
    "OutlineWidthPixels": "shading_outline_width_pixels",
    "ParkedBrakeTorqueNm": "parked_brake_torque_nm",
    "PelvisRadiusM": "pelvis_radius_m",
    "PitchMaxDeg": "pitch_max_deg",
    "PitchMinDeg": "pitch_min_deg",
    "PivotOffset": "pivot_offset",
    "ProbeSphereRadiusM": "probe_sphere_radius_m",
    "ProfileBlendDurationSec": "profile_blend_duration_sec",
    "RampDefaultDeepSoftness": "ramp_default_deep_shadow_softness",
    "RampDefaultDeepThreshold": "ramp_default_deep_shadow_threshold",
    "RampDefaultDeepTint": "ramp_default_deep_shadow_tint",
    "RampDefaultShadowSoftness": "ramp_default_shadow_softness",
    "RampDefaultShadowThreshold": "ramp_default_shadow_threshold",
    "RampDefaultShadowTint": "ramp_default_shadow_tint",
    "RampHairDeepSoftness": "ramp_hair_deep_shadow_softness",
    "RampHairDeepThreshold": "ramp_hair_deep_shadow_threshold",
    "RampHairDeepTint": "ramp_hair_deep_shadow_tint",
    "RampHairShadowSoftness": "ramp_hair_shadow_softness",
    "RampHairShadowThreshold": "ramp_hair_shadow_threshold",
    "RampHairShadowTint": "ramp_hair_shadow_tint",
    "RampSkinDeepSoftness": "ramp_skin_deep_shadow_softness",
    "RampSkinDeepThreshold": "ramp_skin_deep_shadow_threshold",
    "RampSkinDeepTint": "ramp_skin_deep_shadow_tint",
    "RampSkinShadowSoftness": "ramp_skin_shadow_softness",
    "RampSkinShadowThreshold": "ramp_skin_shadow_threshold",
    "RampSkinShadowTint": "ramp_skin_shadow_tint",
    "RearAntiRollStiffness": "rear_anti_roll_stiffness",
    "RearBrakeTorqueNm": "rear_brake_torque_nm",
    "RearLateralGrip": "rear_lateral_grip",
    "RearLongitudinalGrip": "rear_longitudinal_grip",
    "RearSpringDamping": "rear_spring_damping",
    "RearSpringFrequencyHz": "rear_spring_frequency_hz",
    "Restitution": "restitution",
    "ReverseGearRatio": "reverse_gear_ratio",
    "ReverseTopSpeedKmh": "reverse_top_speed_kmh",
    "ReverseTransitionSpeedMps": "reverse_transition_speed_mps",
    "RightExitLocalOffset": "right_exit_local_offset",
    "RimColor": "shading_rim_color",
    "RimDepthThresholdM": "shading_rim_depth_threshold_m",
    "RimEnabled": "shading_rim_enabled",
    "RimLightFacing": "shading_rim_light_facing",
    "RimShadowSideScale": "shading_rim_shadow_side_scale",
    "RimStrength": "shading_rim_strength",
    "RimWidthPixels": "shading_rim_width_pixels",
    "Saturation": "saturation",
    "ScreenAoStrength": "shading_screen_ao_strength",
    "SeeThroughEnabled": "shading_see_through_enabled",
    "SeeThroughOpacity": "shading_see_through_opacity",
    "SelfShadowSkipM": "shading_self_shadow_skip_m",
    "SettleAngularSpeedRad": "settle_angular_speed_rad",
    "SettleLinearSpeedMps": "settle_linear_speed_mps",
    "SettleRequiredDurationSec": "settle_required_duration_sec",
    "ShadowMidPivot": "shadow_mid_pivot",
    "ShadowTint": "shadow_tint",
    "ShiftDownRpm": "shift_down_rpm",
    "ShiftUpRpm": "shift_up_rpm",
    "ShoulderConeDeg": "shoulder_cone_deg",
    "ShoulderOffset": "shoulder_offset",
    "ShoulderTwistDeg": "shoulder_twist_deg",
    "SpecularStrength": "shading_specular_strength",
    "SpineConeDeg": "spine_cone_deg",
    "SpineTwistDeg": "spine_twist_deg",
    "SpotBeamRaymarch": "spot_beam_raymarch",
    "SprintSpeedMps": "sprint_speed_mps",
    "SssStrength": "shading_sss_strength",
    "SssTint": "shading_sss_tint",
    "StableFroxels": "stable_froxels",
    "StandingCapsuleHalfHeightM": "standing_capsule_half_height_m",
    "SteerRateDegPerSec": "steer_rate_deg_per_sec",
    "SteerReturnRateDegPerSec": "steer_return_rate_deg_per_sec",
    "SteeringWheelLocalCenter": "steering_wheel_local_center",
    "SteeringWheelMaxSpinDeg": "steering_wheel_max_spin_deg",
    "SteeringWheelRadiusM": "steering_wheel_radius_m",
    "SteeringWheelTiltDeg": "steering_wheel_tilt_deg",
    "StickToFloorStepDownM": "stick_to_floor_step_down_m",
    "SunScatterScale": "sun_scatter_scale",
    "SuspensionMaxLengthM": "suspension_max_length_m",
    "SuspensionMinLengthM": "suspension_min_length_m",
    "SuspensionPreloadM": "suspension_preload_m",
    "TemporalBlend": "temporal_blend",
    "TopExitLocalOffset": "top_exit_local_offset",
    "TopSpeedKmh": "top_speed_kmh",
    "TorsoImpulseFraction": "torso_impulse_fraction",
    "TorsoRadiusM": "torso_radius_m",
    "TotalMassKg": "total_mass_kg",
    "TrackHalfWidthX": "track_half_width_x",
    "TurnSpeedDegPerSec": "turn_speed_deg_per_sec",
    "UpperArmRadiusM": "upper_arm_radius_m",
    "UpperLegRadiusM": "upper_leg_radius_m",
    "VehicleHitLaunchScale": "vehicle_hit_launch_scale",
    "VehicleHitUpwardScale": "vehicle_hit_upward_scale",
    "WalkSpeedMps": "walk_speed_mps",
    "WheelBaseHalfZ": "wheel_base_half_z",
    "WheelMassKg": "wheel_mass_kg",
    "WheelMountHeightY": "wheel_mount_height_y",
    "WheelRadiusM": "wheel_radius_m",
    "WheelWidthM": "wheel_width_m",
    "YawStabilityDamping": "yaw_stability_damping",
}
TIMELINE_KEYS = {"clip": "clip_path", "camera_clip": "camera_clip_path", "audio": "audio_path"}


def rename(value, parent_key: str = ""):
    if isinstance(value, dict):
        keys = TIMELINE_KEYS if parent_key == "Timeline" else TUNING_KEYS
        return {keys.get(key, key): rename(item, key) for key, item in value.items()}
    if isinstance(value, list):
        return [rename(item, parent_key) for item in value]
    return value


def migrate(path: Path) -> bool:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return False
    renamed = rename(data)
    if renamed == data:
        return False
    path.write_text(to_canonical_text(renamed), encoding="utf-8", newline="\n")
    return True


def main(argv: list[str]) -> int:
    if not argv:
        print(__doc__)
        return 2
    changed = 0
    for arg in argv:
        root = Path(arg)
        files = sorted(root.rglob("*.json")) if root.is_dir() else [root]
        for path in files:
            if migrate(path):
                print(f"migrated {path}")
                changed += 1
    print(f"{changed} file(s) migrated")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
