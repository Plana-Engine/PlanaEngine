#include "plana/anim/SpringBoneSolver.h"

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <numbers>
#include <utility>

#include "plana/core/CanonicalJson.h"

namespace plana::anim {

namespace {

// ---- Tuning JSON ----------------------------------------------------------------------------------

nlohmann::json SerializeParamsToJson(const SpringBoneTuningParams& Params) {
    return nlohmann::json{
        {"schema_version", 1},
        {"enabled", Params.Enabled},
        {"solver",
         {
             {"substeps", Params.Substeps},
             {"max_catch_up_ticks", Params.MaxCatchUpTicks},
             {"collision_iterations", Params.CollisionIterations},
             {"max_joints_per_entity", Params.MaxJointsPerEntity},
             {"reference_rate_hz", Params.ReferenceRateHz},
         }},
        {"multipliers",
         {
             {"stiffness", Params.StiffnessScale},
             {"gravity", Params.GravityScale},
             {"drag", Params.DragScale},
             {"hit_radius", Params.HitRadiusScale},
             {"side_share", Params.SideShare},
         }},
        {"inertia",
         {
             {"clamp_distance_m", Params.InertiaClampDistanceM},
             {"clamp_angle_deg", Params.InertiaClampAngleDeg},
             {"teleport_reset_distance_m", Params.TeleportResetDistanceM},
             {"max_tail_speed_mps", Params.MaxTailSpeedMps},
             {"anchor_inertia_scale", Params.AnchorInertiaScale},
         }},
        {"wind",
         {
             {"direction", {Params.Wind.Direction.x, Params.Wind.Direction.y, Params.Wind.Direction.z}},
             {"strength", Params.Wind.Strength},
             {"gust_amplitude", Params.Wind.GustAmplitude},
             {"gust_frequency_hz", Params.Wind.GustFrequencyHz},
             {"spatial_phase_per_m", Params.Wind.SpatialPhasePerMeter},
         }},
    };
}

bool ReadFloatField(
    const nlohmann::json& Obj,
    const char* Section,
    const char* Key,
    f32 MinVal,
    f32 MaxVal,
    f32& InOutVal,
    std::string& OutError
) {
    const auto It = Obj.find(Key);
    if (It == Obj.end()) {
        return true;
    }
    if (!It->is_number()) {
        OutError = std::string("springbone: '") + Section + "." + Key + "' must be a number";
        return false;
    }
    const auto Val = static_cast<f32>(It->get<f64>());
    if (!std::isfinite(Val)) {
        OutError = std::string("springbone: '") + Section + "." + Key + "' must be finite";
        return false;
    }
    InOutVal = std::clamp(Val, MinVal, MaxVal);
    return true;
}

bool ReadUintField(
    const nlohmann::json& Obj,
    const char* Section,
    const char* Key,
    u32 MinVal,
    u32 MaxVal,
    u32& InOutVal,
    std::string& OutError
) {
    const auto It = Obj.find(Key);
    if (It == Obj.end()) {
        return true;
    }
    if (!It->is_number_integer()) {
        OutError = std::string("springbone: '") + Section + "." + Key + "' must be an integer";
        return false;
    }
    const i64 Val = It->get<i64>();
    InOutVal = static_cast<u32>(std::clamp<i64>(Val, static_cast<i64>(MinVal), static_cast<i64>(MaxVal)));
    return true;
}

bool FindSection(
    const nlohmann::json& Root,
    const char* Key,
    const nlohmann::json*& OutSection,
    std::string& OutError
) {
    OutSection = nullptr;
    const auto It = Root.find(Key);
    if (It == Root.end()) {
        return true;
    }
    if (!It->is_object()) {
        OutError = std::string("springbone: '") + Key + "' must be an object";
        return false;
    }
    OutSection = &*It;
    return true;
}

bool ParseParamsFromJson(const nlohmann::json& Root, SpringBoneTuningParams& OutParams, std::string& OutError) {
    if (!Root.is_object()) {
        OutError = "springbone: root must be a JSON object";
        return false;
    }
    SpringBoneTuningParams Parsed{};

    if (const auto It = Root.find("enabled"); It != Root.end()) {
        if (!It->is_boolean()) {
            OutError = "springbone: 'enabled' must be a boolean";
            return false;
        }
        Parsed.Enabled = It->get<bool>();
    }

    const nlohmann::json* Section = nullptr;
    if (!FindSection(Root, "solver", Section, OutError)) {
        return false;
    }
    if (Section != nullptr &&
        (!ReadUintField(*Section, "solver", "substeps", 1u, 8u, Parsed.Substeps, OutError) ||
         !ReadUintField(*Section, "solver", "max_catch_up_ticks", 1u, 8u, Parsed.MaxCatchUpTicks, OutError) ||
         !ReadUintField(*Section, "solver", "collision_iterations", 0u, 8u, Parsed.CollisionIterations, OutError) ||
         !ReadUintField(*Section, "solver", "max_joints_per_entity", 0u, 4096u, Parsed.MaxJointsPerEntity, OutError) ||
         !ReadFloatField(*Section, "solver", "reference_rate_hz", 1.0f, 1000.0f, Parsed.ReferenceRateHz, OutError))) {
        return false;
    }

    if (!FindSection(Root, "multipliers", Section, OutError)) {
        return false;
    }
    if (Section != nullptr &&
        (!ReadFloatField(*Section, "multipliers", "stiffness", 0.0f, 10.0f, Parsed.StiffnessScale, OutError) ||
         !ReadFloatField(*Section, "multipliers", "gravity", -10.0f, 10.0f, Parsed.GravityScale, OutError) ||
         !ReadFloatField(*Section, "multipliers", "drag", 0.0f, 10.0f, Parsed.DragScale, OutError) ||
         !ReadFloatField(*Section, "multipliers", "hit_radius", 0.0f, 10.0f, Parsed.HitRadiusScale, OutError) ||
         !ReadFloatField(*Section, "multipliers", "side_share", 0.0f, 1.0f, Parsed.SideShare, OutError))) {
        return false;
    }

    if (!FindSection(Root, "inertia", Section, OutError)) {
        return false;
    }
    if (Section != nullptr &&
        (!ReadFloatField(
             *Section,
             "inertia",
             "clamp_distance_m",
             0.0f,
             100.0f,
             Parsed.InertiaClampDistanceM,
             OutError
         ) ||
         !ReadFloatField(*Section, "inertia", "clamp_angle_deg", 0.0f, 180.0f, Parsed.InertiaClampAngleDeg, OutError) ||
         !ReadFloatField(
             *Section,
             "inertia",
             "teleport_reset_distance_m",
             0.0f,
             1.0e6f,
             Parsed.TeleportResetDistanceM,
             OutError
         ) ||
         !ReadFloatField(*Section, "inertia", "max_tail_speed_mps", 0.01f, 1000.0f, Parsed.MaxTailSpeedMps, OutError) ||
         !ReadFloatField(
             *Section,
             "inertia",
             "anchor_inertia_scale",
             0.0f,
             1.0f,
             Parsed.AnchorInertiaScale,
             OutError
         ))) {
        return false;
    }

    if (!FindSection(Root, "wind", Section, OutError)) {
        return false;
    }
    if (Section != nullptr) {
        if (const auto DirectionIt = Section->find("direction"); DirectionIt != Section->end()) {
            if (!DirectionIt->is_array() || DirectionIt->size() != 3u || !(*DirectionIt)[0].is_number() ||
                !(*DirectionIt)[1].is_number() || !(*DirectionIt)[2].is_number()) {
                OutError = "springbone: 'wind.direction' must be an array of 3 numbers";
                return false;
            }
            const core::Vec3 Direction{
                static_cast<f32>((*DirectionIt)[0].get<f64>()),
                static_cast<f32>((*DirectionIt)[1].get<f64>()),
                static_cast<f32>((*DirectionIt)[2].get<f64>()),
            };
            if (!std::isfinite(Direction.x) || !std::isfinite(Direction.y) || !std::isfinite(Direction.z)) {
                OutError = "springbone: 'wind.direction' must be finite";
                return false;
            }
            Parsed.Wind.Direction = Direction;
        }
        if (!ReadFloatField(*Section, "wind", "strength", -100.0f, 100.0f, Parsed.Wind.Strength, OutError) ||
            !ReadFloatField(*Section, "wind", "gust_amplitude", 0.0f, 100.0f, Parsed.Wind.GustAmplitude, OutError) ||
            !ReadFloatField(
                *Section,
                "wind",
                "gust_frequency_hz",
                0.0f,
                100.0f,
                Parsed.Wind.GustFrequencyHz,
                OutError
            ) ||
            !ReadFloatField(
                *Section,
                "wind",
                "spatial_phase_per_m",
                0.0f,
                1000.0f,
                Parsed.Wind.SpatialPhasePerMeter,
                OutError
            )) {
            return false;
        }
    }

    OutParams = Parsed;
    return true;
}

// ---- Solver math ----------------------------------------------------------------------------------

constexpr f32 MinBoneLength = 1.0e-6f;
// Locked rods ignore contacts this close to their head (as a share of the rod): swinging the whole rod to clear a
// collider at its pivot would throw the far end around.
constexpr f32 MinRodContactParam = 0.1f;

[[nodiscard]] core::Vec3 TransformPoint(const core::Mat4& Matrix, const core::Vec3& Point) noexcept {
    return core::Vec3{Matrix * core::Vec4{Point, 1.0f}};
}

[[nodiscard]] bool IsFiniteVec3(const core::Vec3& Vec) noexcept {
    return std::isfinite(Vec.x) && std::isfinite(Vec.y) && std::isfinite(Vec.z);
}

// Shortest-arc rotation taking unit vector From onto unit vector To.
[[nodiscard]] core::Quat RotationBetween(const core::Vec3& From, const core::Vec3& To) noexcept {
    const f32 CosAngle = glm::dot(From, To);
    if (CosAngle >= 1.0f - 1.0e-7f) {
        return core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
    }
    if (CosAngle <= -1.0f + 1.0e-6f) {
        core::Vec3 Axis = glm::cross(core::Vec3{1.0f, 0.0f, 0.0f}, From);
        if (glm::dot(Axis, Axis) < 1.0e-6f) {
            Axis = glm::cross(core::Vec3{0.0f, 1.0f, 0.0f}, From);
        }
        Axis = glm::normalize(Axis);
        return core::Quat{0.0f, Axis.x, Axis.y, Axis.z};
    }
    const core::Vec3 Axis = glm::cross(From, To);
    return glm::normalize(core::Quat{1.0f + CosAngle, Axis.x, Axis.y, Axis.z});
}

// Rotation part of a model-space joint matrix (columns normalized, so joint scale does not leak in).
[[nodiscard]] core::Quat MatrixRotation(const core::Mat4& Matrix) noexcept {
    const core::Mat3 Basis{
        glm::normalize(core::Vec3{Matrix[0]}),
        glm::normalize(core::Vec3{Matrix[1]}),
        glm::normalize(core::Vec3{Matrix[2]}),
    };
    return glm::normalize(glm::quat_cast(Basis));
}

// Projects Tail back onto the bone-length sphere around JointPos.
[[nodiscard]] core::Vec3 ConstrainLength(
    const core::Vec3& Tail,
    const core::Vec3& JointPos,
    f32 Length,
    const core::Vec3& FallbackDirection
) noexcept {
    const core::Vec3 Delta = Tail - JointPos;
    const f32 LenSq = glm::dot(Delta, Delta);
    if (!std::isfinite(LenSq) || LenSq <= 1.0e-12f) {
        return JointPos + FallbackDirection * Length;
    }
    return JointPos + Delta * (Length / std::sqrt(LenSq));
}

// Parameter in [0, 1] of the point on segment P0-P1 closest to segment Q0-Q1 (Q0 == Q1 for a sphere).
f32 ClosestParamToSegment(
    const core::Vec3& P0,
    const core::Vec3& P1,
    const core::Vec3& Q0,
    const core::Vec3& Q1
) noexcept {
    const core::Vec3 D1 = P1 - P0;
    const core::Vec3 D2 = Q1 - Q0;
    const core::Vec3 R = P0 - Q0;
    const f32 A = glm::dot(D1, D1);
    const f32 E = glm::dot(D2, D2);
    if (A <= 1.0e-12f) {
        return 0.0f;
    }
    const f32 C = glm::dot(D1, R);
    if (E <= 1.0e-12f) {
        return std::clamp(-C / A, 0.0f, 1.0f);
    }
    const f32 B = glm::dot(D1, D2);
    const f32 F = glm::dot(D2, R);
    const f32 Denom = A * E - B * B;
    f32 S = Denom > 1.0e-12f ? std::clamp((B * F - C * E) / Denom, 0.0f, 1.0f) : 0.0f;
    const f32 T = (B * S + F) / E;
    if (T < 0.0f) {
        S = std::clamp(-C / A, 0.0f, 1.0f);
    } else if (T > 1.0f) {
        S = std::clamp((B - C) / A, 0.0f, 1.0f);
    }
    return S;
}

// Moves a tail that already lies on the bone-length sphere around JointPos out of a collider while
// staying on that sphere (exact for spheres; capsules converge over the collision iterations).
// Returns true when the tail was inside the collider and got moved.
bool ResolveColliderOnBoneSphere(
    const SpringBoneModelCollider& Collider,
    f32 JointHitRadius,
    const core::Vec3& JointPos,
    f32 Length,
    const core::Vec3& FallbackDirection,
    bool AllowFlip,
    core::Vec3& InOutTail
) noexcept {
    core::Vec3 Closest = Collider.PointA;
    if (Collider.IsCapsule) {
        const core::Vec3 Segment = Collider.PointB - Collider.PointA;
        const f32 SegLenSq = glm::dot(Segment, Segment);
        if (SegLenSq > 1.0e-12f) {
            const f32 Param = std::clamp(glm::dot(InOutTail - Collider.PointA, Segment) / SegLenSq, 0.0f, 1.0f);
            Closest = Collider.PointA + Segment * Param;
        }
    }
    const f32 MinDist = Collider.Radius + JointHitRadius;
    const core::Vec3 Delta = InOutTail - Closest;
    if (MinDist <= 0.0f || glm::dot(Delta, Delta) >= MinDist * MinDist) {
        return false;
    }

    const core::Vec3 ToCollider = Closest - JointPos;
    const f32 CenterDist = glm::length(ToCollider);
    if (CenterDist <= 1.0e-6f) {
        // Collider centered on the joint itself: every tail direction is equally (in)valid.
        return false;
    }
    const core::Vec3 Axis = ToCollider / CenterDist;
    // Tail directions with cos(angle to Axis) <= CosLimit are outside the collider.
    const f32 CosLimit = (Length * Length + CenterDist * CenterDist - MinDist * MinDist) / (2.0f * Length * CenterDist);
    if (CosLimit >= 1.0f) {
        return false;
    }
    if (CosLimit <= -1.0f) {
        // The whole bone sphere is inside the collider: point straight away from it (when allowed).
        if (!AllowFlip) {
            return false;
        }
        InOutTail = JointPos - Axis * Length;
        return true;
    }
    const core::Vec3 TailDirection = (InOutTail - JointPos) / Length;
    const f32 CosTail = glm::dot(TailDirection, Axis);
    core::Vec3 Perp = TailDirection - Axis * CosTail;
    f32 PerpLenSq = glm::dot(Perp, Perp);
    if (PerpLenSq <= 1.0e-10f) {
        Perp = FallbackDirection - Axis * glm::dot(FallbackDirection, Axis);
        PerpLenSq = glm::dot(Perp, Perp);
        if (PerpLenSq <= 1.0e-10f) {
            Perp = glm::cross(Axis, core::Vec3{0.0f, 1.0f, 0.0f});
            PerpLenSq = glm::dot(Perp, Perp);
            if (PerpLenSq <= 1.0e-10f) {
                Perp = glm::cross(Axis, core::Vec3{1.0f, 0.0f, 0.0f});
                PerpLenSq = glm::dot(Perp, Perp);
            }
        }
    }
    Perp /= std::sqrt(PerpLenSq);
    const f32 SinLimit = std::sqrt(std::max(0.0f, 1.0f - CosLimit * CosLimit));
    InOutTail = JointPos + (Axis * CosLimit + Perp * SinLimit) * Length;
    return true;
}

// Pulls a tail on the bone-length sphere back inside the cone of half angle MaxAngle around RestDirection.
// Returns true when the tail was outside the cone.
bool ClampSwingAngle(
    const core::Vec3& JointPos,
    f32 Length,
    const core::Vec3& RestDirection,
    f32 MaxAngle,
    f32 CosMaxAngle,
    core::Vec3& InOutTail
) noexcept {
    const core::Vec3 TailDirection = (InOutTail - JointPos) / Length;
    const f32 CosTail = glm::dot(TailDirection, RestDirection);
    if (CosTail >= CosMaxAngle) {
        return false;
    }
    core::Vec3 Perp = TailDirection - RestDirection * CosTail;
    f32 PerpLenSq = glm::dot(Perp, Perp);
    if (PerpLenSq <= 1.0e-10f) {
        // Tail flipped straight back: any side works; pick one deterministically.
        Perp = glm::cross(RestDirection, core::Vec3{0.0f, 1.0f, 0.0f});
        PerpLenSq = glm::dot(Perp, Perp);
        if (PerpLenSq <= 1.0e-10f) {
            Perp = glm::cross(RestDirection, core::Vec3{1.0f, 0.0f, 0.0f});
            PerpLenSq = glm::dot(Perp, Perp);
        }
    }
    Perp /= std::sqrt(PerpLenSq);
    InOutTail = JointPos + (RestDirection * CosMaxAngle + Perp * std::sin(MaxAngle)) * Length;
    return true;
}

}  // namespace

// ---- SpringBoneTuningStore ------------------------------------------------------------------------

bool SpringBoneTuningStore::LoadFromFile(const platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) {
    std::string Text;
    if (!Vfs.ReadText(LogicalPath, Text)) {
        return false;
    }
    return LoadFromJsonString(Text);
}

bool SpringBoneTuningStore::LoadFromJsonString(std::string_view JsonText) {
    const nlohmann::json Root = nlohmann::json::parse(JsonText, nullptr, false, true);
    std::string Error;
    return LoadFromJson(Root, Error);
}

bool SpringBoneTuningStore::LoadFromJson(const nlohmann::json& Root, std::string& OutError) {
    SpringBoneTuningParams Parsed{};
    if (!ParseParamsFromJson(Root, Parsed, OutError)) {
        return false;
    }
    Params = Parsed;
    ++Revision;
    return true;
}

bool SpringBoneTuningStore::SaveToFile(platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) const {
    const std::string Dump = core::ToCanonicalJsonText(SerializeParamsToJson(Params));
    return Vfs.WriteTextAtomic(LogicalPath, Dump);
}

bool SpringBoneTuningStore::PatchFromJson(const nlohmann::json& Patch, std::string& OutError) {
    if (!Patch.is_object()) {
        OutError = "springbone: patch must be a JSON object";
        return false;
    }
    nlohmann::json Merged = SerializeParamsToJson(Params);
    Merged.merge_patch(Patch);
    SpringBoneTuningParams Parsed{};
    if (!ParseParamsFromJson(Merged, Parsed, OutError)) {
        return false;
    }
    Params = Parsed;
    ++Revision;
    return true;
}

void SpringBoneTuningStore::ResetDefaults() {
    Params = SpringBoneTuningParams{};
    ++Revision;
}

void SpringBoneTuningStore::SetParams(const SpringBoneTuningParams& NewParams) {
    Params = NewParams;
    ++Revision;
}

nlohmann::json SpringBoneTuningStore::Inspect() const {
    nlohmann::json Out = SerializeParamsToJson(Params);
    Out["revision"] = Revision;
    return Out;
}

// ---- Solver ---------------------------------------------------------------------------------------

core::Vec3 EvaluateSpringBoneWind(
    const SpringBoneWindParams& Wind,
    f64 SimTimeSeconds,
    const core::DVec3& WorldPosition
) noexcept {
    const f32 DirectionLenSq = glm::dot(Wind.Direction, Wind.Direction);
    if (!std::isfinite(DirectionLenSq) || DirectionLenSq <= 1.0e-12f) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const core::Vec3 Direction = Wind.Direction / std::sqrt(DirectionLenSq);
    f32 Gust = 0.0f;
    if (Wind.GustAmplitude != 0.0f) {
        // Travelling wave along the wind direction; the fixed inharmonic overtone only shapes the gust
        // profile (keeps it from reading as a pure sine) and is intentionally not a balance parameter.
        constexpr f64 TwoPi = 2.0 * std::numbers::pi_v<f64>;
        const f64 Along = WorldPosition.x * static_cast<f64>(Direction.x) +
            WorldPosition.y * static_cast<f64>(Direction.y) + WorldPosition.z * static_cast<f64>(Direction.z);
        const f64 Phase = TwoPi * static_cast<f64>(Wind.GustFrequencyHz) * SimTimeSeconds -
            static_cast<f64>(Wind.SpatialPhasePerMeter) * Along;
        const f64 Wave = (std::sin(Phase) + 0.5 * std::sin(2.3 * Phase + 1.7)) / 1.5;
        Gust = std::isfinite(Wave) ? static_cast<f32>(Wave) : 0.0f;
    }
    return Direction * (Wind.Strength + Wind.GustAmplitude * Gust);
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void BuildSpringBoneRig(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDesc& Desc,
    u32 MaxJoints,
    SpringBoneRig& OutRig
) {
    OutRig = SpringBoneRig{};
    OutRig.RigBuilt = true;
    const usize JointCount = Skeleton.Joints.size();
    if (JointCount == 0 || Desc.Springs.empty()) {
        return;
    }

    const auto ResolveJoint = [&](const std::string& Name, i32 CachedIndex) -> i32 {
        if (CachedIndex >= 0 && std::cmp_less(CachedIndex, JointCount) &&
            (Name.empty() || Skeleton.Joints[static_cast<usize>(CachedIndex)].Name == Name)) {
            return CachedIndex;
        }
        return Name.empty() ? -1 : Skeleton.FindJointIndexByName(Name);
    };

    // Colliders (unresolvable ones are dropped).
    std::vector<i32> ColliderRemap(Desc.Colliders.size(), -1);
    for (usize Idx = 0; Idx < Desc.Colliders.size(); ++Idx) {
        const asset::SpringBoneColliderDesc& Src = Desc.Colliders[Idx];
        const i32 JointIdx = ResolveJoint(Src.JointName, Src.JointIndex);
        if (JointIdx < 0 || !std::isfinite(Src.Radius) || !IsFiniteVec3(Src.Offset) || !IsFiniteVec3(Src.Tail)) {
            continue;
        }
        SpringBoneRigCollider Dst{};
        Dst.JointIndex = static_cast<u32>(JointIdx);
        Dst.IsCapsule = (Src.Shape == asset::SpringBoneColliderShape::Capsule);
        Dst.Offset = Src.Offset;
        Dst.Tail = Dst.IsCapsule ? Src.Tail : Src.Offset;
        Dst.Radius = std::max(0.0f, Src.Radius);
        ColliderRemap[Idx] = static_cast<i32>(OutRig.Colliders.size());
        OutRig.Colliders.push_back(Dst);
    }

    std::vector<i32> SimIndexOfJoint(JointCount, -1);
    std::vector<u32> Chain;
    for (const asset::SpringBoneSpringDesc& Spring : Desc.Springs) {
        // Flatten this spring's collider groups into one de-duplicated reference range.
        const auto RefBegin = static_cast<u32>(OutRig.ColliderRefs.size());
        for (const u32 GroupIdx : Spring.ColliderGroupIndices) {
            if (GroupIdx >= Desc.ColliderGroups.size()) {
                continue;
            }
            for (const u32 RawCollider : Desc.ColliderGroups[GroupIdx].ColliderIndices) {
                if (RawCollider >= ColliderRemap.size() || ColliderRemap[RawCollider] < 0) {
                    continue;
                }
                const auto Mapped = static_cast<u32>(ColliderRemap[RawCollider]);
                const auto RangeBegin = OutRig.ColliderRefs.begin() + static_cast<std::ptrdiff_t>(RefBegin);
                if (std::find(RangeBegin, OutRig.ColliderRefs.end(), Mapped) == OutRig.ColliderRefs.end()) {
                    OutRig.ColliderRefs.push_back(Mapped);
                }
            }
        }
        const u32 RefCount = static_cast<u32>(OutRig.ColliderRefs.size()) - RefBegin;

        // Resolve the chain up to its first broken link: each joint must be a direct child of the previous one
        // so the animated local transforms along the chain define the bone axes.
        Chain.clear();
        for (const asset::SpringBoneJointDesc& Src : Spring.Joints) {
            const i32 JointIdx = ResolveJoint(Src.JointName, Src.JointIndex);
            if (JointIdx < 0 || SimIndexOfJoint[static_cast<usize>(JointIdx)] >= 0 ||
                (!Chain.empty() &&
                 std::cmp_not_equal(Skeleton.Joints[static_cast<usize>(JointIdx)].ParentIndex, Chain.back()))) {
                break;
            }
            Chain.push_back(static_cast<u32>(JointIdx));
        }
        const usize Count = Chain.size();
        const bool HasVirtualTail = Count == Spring.Joints.size() && IsFiniteVec3(Spring.EndTailLocalOffset) &&
            glm::dot(Spring.EndTailLocalOffset, Spring.EndTailLocalOffset) > MinBoneLength * MinBoneLength;
        bool AnySimulated = false;
        for (usize Idx = 0; Idx < Count; ++Idx) {
            const asset::SpringBoneJointDesc& Src = Spring.Joints[Idx];
            const bool IsLast = (Idx + 1u == Count);
            if (IsLast && !HasVirtualTail) {
                break;
            }
            // A rigid joint keeps its animated pose relative to its parent: the previous swinging joint carries it.
            // A chain that is rigid all the way down becomes one locked rod when it has colliders, so they can still
            // push it aside; otherwise the animated parent carries a rigid run at the chain root.
            const bool Locked = Src.Rigid && Idx == 0u && RefCount > 0u &&
                std::all_of(Spring.Joints.begin(),
                            Spring.Joints.begin() + static_cast<std::ptrdiff_t>(Count - 1u),
                            [](const asset::SpringBoneJointDesc& Joint) {
                                return Joint.Rigid;
                            });
            if (Src.Rigid && !Locked) {
                continue;
            }
            if (OutRig.SimJoints.size() >= MaxJoints) {
                ++OutRig.JointsOverBudget;
                continue;
            }
            SpringBoneSimJoint Dst{};
            Dst.JointIndex = Chain[Idx];
            // The tail is the next swinging joint; rigid joints up to it swing along with this one. Past the last
            // swinging joint the tail is the chain's end: its last joint, or the virtual tail below it.
            usize TailIdx = Idx;
            while (TailIdx + 1u < Count && (TailIdx == Idx || Spring.Joints[TailIdx].Rigid)) {
                ++TailIdx;
            }
            const bool EndsInVirtualTail =
                HasVirtualTail && (TailIdx == Idx || (TailIdx + 1u == Count && Spring.Joints[TailIdx].Rigid));
            Dst.TailPathBegin = static_cast<u32>(OutRig.TailPaths.size());
            Dst.TailPathCount = static_cast<u32>(TailIdx - Idx);
            OutRig.TailPaths.insert(
                OutRig.TailPaths.end(),
                Chain.begin() + static_cast<std::ptrdiff_t>(Idx + 1u),
                Chain.begin() + static_cast<std::ptrdiff_t>(TailIdx + 1u)
            );
            Dst.Locked = Locked;
            Dst.VirtualTailLocal = EndsInVirtualTail ? Spring.EndTailLocalOffset : core::Vec3{0.0f, 0.0f, 0.0f};
            Dst.HitRadius = std::isfinite(Src.HitRadius) ? std::max(0.0f, Src.HitRadius) : 0.0f;
            Dst.Stiffness = std::isfinite(Src.Stiffness) ? std::max(0.0f, Src.Stiffness) : 0.0f;
            Dst.GravityPower = std::isfinite(Src.GravityPower) ? Src.GravityPower : 0.0f;
            const f32 DirectionLenSq = glm::dot(Src.GravityDir, Src.GravityDir);
            Dst.GravityDir = (std::isfinite(DirectionLenSq) && DirectionLenSq > 1.0e-12f)
                ? (Src.GravityDir / std::sqrt(DirectionLenSq))
                : core::Vec3{0.0f, -1.0f, 0.0f};
            Dst.DragForce = std::isfinite(Src.DragForce) ? std::clamp(Src.DragForce, 0.0f, 1.0f) : 0.5f;
            // Limits at or beyond pi cannot bind; store them as unlimited.
            Dst.MaxAngleRad =
                (std::isfinite(Src.MaxAngleRad) && Src.MaxAngleRad > 0.0f && Src.MaxAngleRad < std::numbers::pi_v<f32>)
                ? Src.MaxAngleRad
                : 0.0f;
            Dst.PosePull = std::isfinite(Src.PosePull) ? std::clamp(Src.PosePull, 0.0f, 1.0f) : 0.0f;
            Dst.ColliderRefBegin = RefBegin;
            Dst.ColliderRefCount = RefCount;
            SimIndexOfJoint[Chain[Idx]] = static_cast<i32>(OutRig.SimJoints.size());
            OutRig.SimJoints.push_back(Dst);
            AnySimulated = true;
        }
        if (AnySimulated) {
            ++OutRig.ChainCount;
        }
    }

    if (OutRig.SimJoints.empty()) {
        OutRig.TailPaths.clear();
        OutRig.Colliders.clear();
        OutRig.ColliderRefs.clear();
        return;
    }

    for (const asset::SpringBoneSpringDesc& Spring : Desc.Springs) {
        for (const asset::SpringBoneJointDesc& Src : Spring.Joints) {
            const i32 JointIdx = Src.SideJointNames.empty() ? -1 : ResolveJoint(Src.JointName, Src.JointIndex);
            const i32 SimIdx = JointIdx >= 0 ? SimIndexOfJoint[static_cast<usize>(JointIdx)] : -1;
            if (SimIdx < 0 || OutRig.SimJoints[static_cast<usize>(SimIdx)].Locked) {
                continue;
            }
            SpringBoneSimJoint& Joint = OutRig.SimJoints[static_cast<usize>(SimIdx)];
            Joint.SideBegin = static_cast<u32>(OutRig.SideJoints.size());
            for (const std::string& SideName : Src.SideJointNames) {
                const i32 SideJoint = ResolveJoint(SideName, -1);
                const i32 SideSim = SideJoint >= 0 ? SimIndexOfJoint[static_cast<usize>(SideJoint)] : -1;
                if (SideSim >= 0 && SideSim != SimIdx) {
                    OutRig.SideJoints.push_back(static_cast<u32>(SideSim));
                }
            }
            Joint.SideCount = static_cast<u32>(OutRig.SideJoints.size()) - Joint.SideBegin;
        }
    }

    // Parent-before-child ordering of every spring joint and all of their descendants.
    std::vector<u32> Depth(JointCount, 0u);
    for (usize JIdx = 0; JIdx < JointCount; ++JIdx) {
        u32 Hops = 0;
        i32 Cursor = Skeleton.Joints[JIdx].ParentIndex;
        while (Cursor >= 0 && std::cmp_less(Cursor, JointCount) && Hops < JointCount) {
            ++Hops;
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        Depth[JIdx] = Hops;
    }
    std::vector<u32> Order(JointCount);
    for (usize JIdx = 0; JIdx < JointCount; ++JIdx) {
        Order[JIdx] = static_cast<u32>(JIdx);
    }
    std::ranges::sort(Order, [&Depth](u32 Lhs, u32 Rhs) {
        return (Depth[Lhs] != Depth[Rhs]) ? (Depth[Lhs] < Depth[Rhs]) : (Lhs < Rhs);
    });
    std::vector<u8> Affected(JointCount, 0u);
    for (const u32 JIdx : Order) {
        const i32 Parent = Skeleton.Joints[JIdx].ParentIndex;
        const bool ParentAffected =
            Parent >= 0 && std::cmp_less(Parent, JointCount) && Affected[static_cast<usize>(Parent)] != 0u;
        if (SimIndexOfJoint[JIdx] >= 0 || ParentAffected) {
            Affected[JIdx] = 1u;
            OutRig.Nodes.push_back(SpringBoneRigNode{.JointIndex = JIdx, .SimJointIndex = SimIndexOfJoint[JIdx]});
        }
    }

    // Chain anchors: the nearest ancestor the solver never touches, so its matrix is the animated body pose.
    std::vector<i32> AnchorOfJoint(JointCount, -1);
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        i32 Cursor = Skeleton.Joints[Joint.JointIndex].ParentIndex;
        for (usize Hops = 0; Hops < JointCount && Cursor >= 0 && std::cmp_less(Cursor, JointCount) &&
             Affected[static_cast<usize>(Cursor)] != 0u;
             ++Hops) {
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        if (Cursor < 0 || !std::cmp_less(Cursor, JointCount)) {
            continue;
        }
        i32& Anchor = AnchorOfJoint[static_cast<usize>(Cursor)];
        if (Anchor < 0) {
            Anchor = static_cast<i32>(OutRig.AnchorJoints.size());
            OutRig.AnchorJoints.push_back(static_cast<u32>(Cursor));
        }
        Joint.AnchorIndex = Anchor;
    }

    std::vector<core::Mat4> BindModel;
    asset::ComputeSkeletonBindModelMatrices(Skeleton, BindModel);

    // Colliders on bones the solver moves follow the solved pose: StepSpringBones re-poses them right after the
    // spring joint that drives them, so a joint only collides with the ones driven by a joint solved before it (an
    // inner skirt is solved before the coat over it). The rest are dropped, as are moving colliders farther from the
    // joint's tail in the bind pose than its bone length (they cannot reach it while both ride the same body).
    std::vector<i32> NodeRank(JointCount, -1);
    for (usize Rank = 0; Rank < OutRig.Nodes.size(); ++Rank) {
        NodeRank[OutRig.Nodes[Rank].JointIndex] = static_cast<i32>(Rank);
    }
    std::vector<i32> DriverOfCollider(OutRig.Colliders.size(), -1);
    for (usize Idx = 0; Idx < OutRig.Colliders.size(); ++Idx) {
        i32 Cursor = static_cast<i32>(OutRig.Colliders[Idx].JointIndex);
        for (usize Hops = 0; Hops < JointCount && Cursor >= 0 && Affected[static_cast<usize>(Cursor)] != 0u; ++Hops) {
            if (SimIndexOfJoint[static_cast<usize>(Cursor)] >= 0) {
                DriverOfCollider[Idx] = SimIndexOfJoint[static_cast<usize>(Cursor)];
                break;
            }
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
    }
    for (usize SimIdx = 0; SimIdx < OutRig.SimJoints.size(); ++SimIdx) {
        SpringBoneSimJoint& Joint = OutRig.SimJoints[SimIdx];
        Joint.DrivenColliderBegin = static_cast<u32>(OutRig.DrivenColliders.size());
        for (usize Idx = 0; Idx < OutRig.Colliders.size(); ++Idx) {
            if (std::cmp_equal(DriverOfCollider[Idx], SimIdx)) {
                OutRig.DrivenColliders.push_back(static_cast<u32>(Idx));
            }
        }
        Joint.DrivenColliderCount = static_cast<u32>(OutRig.DrivenColliders.size()) - Joint.DrivenColliderBegin;
    }
    const auto BindDistance = [&BindModel](const SpringBoneRigCollider& Collider, const core::Vec3& Point) {
        const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
        const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
        const core::Vec3 Segment = TransformPoint(ColliderMatrix, Collider.Tail) - PointA;
        const f32 SegLenSq = glm::dot(Segment, Segment);
        const f32 Param =
            SegLenSq > 1.0e-12f ? std::clamp(glm::dot(Point - PointA, Segment) / SegLenSq, 0.0f, 1.0f) : 0.0f;
        return glm::length(Point - (PointA + Segment * Param)) -
            Collider.Radius * glm::length(core::Vec3{ColliderMatrix[0]});
    };
    const auto TailFrameOf = [&OutRig](const SpringBoneSimJoint& Joint) {
        return Joint.TailPathCount > 0u ? OutRig.TailPaths[Joint.TailPathBegin + Joint.TailPathCount - 1u]
                                        : Joint.JointIndex;
    };
    std::vector<u32> JointRefs;
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        const auto Begin = static_cast<u32>(JointRefs.size());
        const core::Vec3 BindHead{BindModel[Joint.JointIndex][3]};
        const core::Vec3 BindTail = TransformPoint(BindModel[TailFrameOf(Joint)], Joint.VirtualTailLocal);
        const f32 Reach = glm::length(BindTail - BindHead) + Joint.HitRadius;
        for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
            const u32 ColliderIdx = OutRig.ColliderRefs[Joint.ColliderRefBegin + Ref];
            const SpringBoneRigCollider& Collider = OutRig.Colliders[ColliderIdx];
            const i32 Driver = DriverOfCollider[ColliderIdx];
            if (Driver >= 0 &&
                (NodeRank[OutRig.SimJoints[static_cast<usize>(Driver)].JointIndex] >= NodeRank[Joint.JointIndex] ||
                 BindDistance(Collider, BindTail) > Reach)) {
                continue;
            }
            JointRefs.push_back(ColliderIdx);
        }
        Joint.ColliderRefBegin = Begin;
        Joint.ColliderRefCount = static_cast<u32>(JointRefs.size()) - Begin;
    }
    OutRig.ColliderRefs = std::move(JointRefs);

    // Collider allowances from the bind pose.
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        Joint.ColliderAllowanceBegin = static_cast<u32>(OutRig.ColliderAllowances.size());
        const u32 TailFrameJoint = Joint.TailPathCount > 0u
            ? OutRig.TailPaths[Joint.TailPathBegin + Joint.TailPathCount - 1u]
            : Joint.JointIndex;
        const core::Vec3 BindTail = TransformPoint(BindModel[TailFrameJoint], Joint.VirtualTailLocal);
        const core::Vec3 BindHead{BindModel[Joint.JointIndex][3]};
        for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
            const SpringBoneRigCollider& Collider = OutRig.Colliders[OutRig.ColliderRefs[Joint.ColliderRefBegin + Ref]];
            const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
            const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
            const core::Vec3 Segment = TransformPoint(ColliderMatrix, Collider.Tail) - PointA;
            // A locked rod collides along its whole length (see StepSpringBones), so measure at its closest point.
            const core::Vec3 Probe = Joint.Locked
                ? glm::mix(BindHead, BindTail, ClosestParamToSegment(BindHead, BindTail, PointA, PointA + Segment))
                : BindTail;
            const f32 SegLenSq = glm::dot(Segment, Segment);
            const f32 Param =
                SegLenSq > 1.0e-12f ? std::clamp(glm::dot(Probe - PointA, Segment) / SegLenSq, 0.0f, 1.0f) : 0.0f;
            const f32 Overlap = Collider.Radius * glm::length(core::Vec3{ColliderMatrix[0]}) + Joint.HitRadius -
                glm::length(Probe - (PointA + Segment * Param));
            OutRig.ColliderAllowances.push_back(std::isfinite(Overlap) ? std::max(0.0f, Overlap) : 0.0f);
        }
    }
}

void PrepareSpringBoneSimulation(const SpringBoneRig& Rig, SpringBoneSimState& Sim) {
    const usize JointCount = Rig.SimJoints.size();
    if (Sim.CurrentTails.size() == JointCount && Sim.PrevTails.size() == JointCount &&
        Sim.PrevJointHeads.size() == JointCount && Sim.PrevRestTails.size() == JointCount &&
        Sim.ModelColliders.size() == Rig.Colliders.size() && Sim.PrevModelColliders.size() == Rig.Colliders.size() &&
        Sim.PrevAnchorPositions.size() == Rig.AnchorJoints.size() &&
        Sim.PrevAnchorRotations.size() == Rig.AnchorJoints.size()) {
        return;
    }
    ResetSpringBoneSimulation(Sim);
    Sim.CurrentTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PrevTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PrevJointHeads.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PrevRestTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.ModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PrevModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PrevAnchorPositions.assign(Rig.AnchorJoints.size(), core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PrevAnchorRotations.assign(Rig.AnchorJoints.size(), core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
}

void ResetSpringBoneSimulation(SpringBoneSimState& Sim) noexcept {
    if (Sim.SimInitialized) {
        ++Sim.ResetCount;
    }
    Sim.SimInitialized = false;
    Sim.LastSubsteps = 0;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void StepSpringBones(
    const asset::SkeletonAssetData& Skeleton,
    const SpringBoneTuningParams& Tuning,
    const SpringBoneStepInput& Input,
    std::span<const JointLocalTransform> LocalPoses,
    std::span<core::Mat4> ModelSpaceMatrices,
    std::span<core::Mat4> SkinningMatrices,
    const SpringBoneRig& Rig,
    SpringBoneSimState& Sim
) noexcept {
    const usize JointCount = Skeleton.Joints.size();
    if (!Rig.RigBuilt || Rig.SimJoints.empty() || LocalPoses.size() != JointCount ||
        ModelSpaceMatrices.size() != JointCount || SkinningMatrices.size() != JointCount ||
        Sim.CurrentTails.size() != Rig.SimJoints.size() || Sim.PrevTails.size() != Rig.SimJoints.size() ||
        Sim.PrevJointHeads.size() != Rig.SimJoints.size() || Sim.PrevRestTails.size() != Rig.SimJoints.size() ||
        Sim.ModelColliders.size() != Rig.Colliders.size() || Sim.PrevModelColliders.size() != Rig.Colliders.size() ||
        Sim.PrevAnchorPositions.size() != Rig.AnchorJoints.size() ||
        Sim.PrevAnchorRotations.size() != Rig.AnchorJoints.size()) {
        return;
    }

    // ---- Step scheduling: fixed tick split into substeps; throttled evaluations catch up -----------
    const f32 Dt = (std::isfinite(Input.DeltaSeconds) && Input.DeltaSeconds > 0.0f) ? Input.DeltaSeconds : 0.0f;
    const f32 TickDt = (std::isfinite(Input.TickSeconds) && Input.TickSeconds > 0.0f) ? Input.TickSeconds : Dt;
    u32 TickCount = 0;
    if (Dt > 0.0f) {
        const f32 RawTicks = std::round(Dt / TickDt);
        const f32 MaxTicks = static_cast<f32>(std::max(1u, Tuning.MaxCatchUpTicks));
        TickCount = static_cast<u32>(std::clamp(RawTicks, 1.0f, MaxTicks));
    }
    const u32 StepCount = TickCount * std::max(1u, Tuning.Substeps);
    const f32 SubDt = (StepCount > 0u) ? (Dt / static_cast<f32>(StepCount)) : 0.0f;
    const f32 TickCountF = static_cast<f32>(TickCount);

    const f32 RawScale = std::abs(Input.EntityUniformScale);
    const f32 EntityScale = (std::isfinite(RawScale) && RawScale > 1.0e-4f) ? RawScale : 1.0f;
    const f32 InvScale = 1.0f / EntityScale;
    const core::Quat EntityRot = Input.EntityWorldRot;
    const core::Quat InvEntityRot = glm::conjugate(EntityRot);

    // ---- Inertia clamp: keep tails in world space while the character moves, up to a limit ---------
    if (Sim.SimInitialized && StepCount > 0u) {
        const core::DVec3 RootDelta = Input.EntityWorldPos.OffsetFrom(Sim.PrevEntityWorldPos);
        const f64 RootDist = std::sqrt(glm::dot(RootDelta, RootDelta));
        if (!std::isfinite(RootDist) ||
            RootDist > static_cast<f64>(Tuning.TeleportResetDistanceM) * static_cast<f64>(TickCountF)) {
            ResetSpringBoneSimulation(Sim);
        } else {
            core::Vec3 WorldShift{
                static_cast<f32>(-RootDelta.x),
                static_cast<f32>(-RootDelta.y),
                static_cast<f32>(-RootDelta.z),
            };
            const f32 RootDistF = static_cast<f32>(RootDist);
            const f32 MaxDist = Tuning.InertiaClampDistanceM * TickCountF;
            if (RootDistF > MaxDist) {
                WorldShift *= (RootDistF > 0.0f) ? (MaxDist / RootDistF) : 0.0f;
            }
            const core::Vec3 ModelShift = (InvEntityRot * WorldShift) * InvScale;

            core::Quat RelRot{1.0f, 0.0f, 0.0f, 0.0f};
            const core::Quat& PrevRot = Sim.PrevEntityWorldRot;
            const bool RotChanged = PrevRot.w != EntityRot.w || PrevRot.x != EntityRot.x || PrevRot.y != EntityRot.y ||
                PrevRot.z != EntityRot.z;
            if (RotChanged) {
                RelRot = glm::normalize(InvEntityRot * PrevRot);
                if (RelRot.w < 0.0f) {
                    RelRot = -RelRot;
                }
                const f32 Angle = 2.0f * std::acos(std::clamp(RelRot.w, -1.0f, 1.0f));
                const f32 MaxAngle = glm::radians(Tuning.InertiaClampAngleDeg) * TickCountF;
                if (Angle > MaxAngle) {
                    RelRot = (Angle > 1.0e-6f)
                        ? glm::normalize(glm::slerp(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, RelRot, MaxAngle / Angle))
                        : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                }
                if (!std::isfinite(RelRot.w) || !std::isfinite(RelRot.x) || !std::isfinite(RelRot.y) ||
                    !std::isfinite(RelRot.z)) {
                    RelRot = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                }
            }
            const bool HasShift = ModelShift.x != 0.0f || ModelShift.y != 0.0f || ModelShift.z != 0.0f;
            if (RotChanged || HasShift) {
                // The last tick's animated pose moves with the tails: substeps then carry the joints along the
                // character's (clamped) world motion instead of jumping.
                for (usize Idx = 0; Idx < Sim.CurrentTails.size(); ++Idx) {
                    Sim.CurrentTails[Idx] = RelRot * Sim.CurrentTails[Idx] + ModelShift;
                    Sim.PrevTails[Idx] = RelRot * Sim.PrevTails[Idx] + ModelShift;
                    Sim.PrevJointHeads[Idx] = RelRot * Sim.PrevJointHeads[Idx] + ModelShift;
                    Sim.PrevRestTails[Idx] = RelRot * Sim.PrevRestTails[Idx] + ModelShift;
                }
                for (SpringBoneModelCollider& Collider : Sim.PrevModelColliders) {
                    Collider.PointA = RelRot * Collider.PointA + ModelShift;
                    Collider.PointB = RelRot * Collider.PointB + ModelShift;
                }
            }
        }
    }
    // A zero-dt evaluation (paused frame, offscreen capture) is read-only: it poses the joints from
    // the held tails but never commits simulation state, so extra evaluations cannot change later ticks.
    const bool CommitState = StepCount > 0u;
    if (CommitState) {
        Sim.PrevEntityWorldPos = Input.EntityWorldPos;
        Sim.PrevEntityWorldRot = EntityRot;
    }

    // ---- Colliders follow their bones (ones on solved joints again once their node is solved) -------
    const auto PoseCollider = [&](usize Idx, const core::Mat4& BoneMatrix) {
        const SpringBoneRigCollider& Src = Rig.Colliders[Idx];
        SpringBoneModelCollider& Dst = Sim.ModelColliders[Idx];
        Dst.PointA = TransformPoint(BoneMatrix, Src.Offset);
        Dst.PointB = Src.IsCapsule ? TransformPoint(BoneMatrix, Src.Tail) : Dst.PointA;
        Dst.Radius = Src.Radius * glm::length(core::Vec3{BoneMatrix[0]});
        Dst.IsCapsule = Src.IsCapsule;
        if (!Sim.SimInitialized) {
            Sim.PrevModelColliders[Idx] = Dst;
        }
    };
    for (usize Idx = 0; Idx < Rig.Colliders.size(); ++Idx) {
        PoseCollider(Idx, ModelSpaceMatrices[Rig.Colliders[Idx].JointIndex]);
    }
    // Called before a spring joint's solved matrix is stored: the matrices below it still hold the animated pose, so
    // the joint's solved-over-animated delta carries its driven colliders to where the solved bones will be.
    const auto PoseDrivenColliders = [&](const SpringBoneSimJoint& Joint, usize JIdx, const core::Mat4& SolvedMatrix) {
        if (Joint.DrivenColliderCount == 0u) {
            return;
        }
        const core::Mat4 Delta = SolvedMatrix * glm::inverse(ModelSpaceMatrices[JIdx]);
        for (u32 Ref = 0; Ref < Joint.DrivenColliderCount; ++Ref) {
            const u32 Idx = Rig.DrivenColliders[Joint.DrivenColliderBegin + Ref];
            PoseCollider(Idx, Delta * ModelSpaceMatrices[Rig.Colliders[Idx].JointIndex]);
        }
    };

    const f32 RefHz = std::max(1.0f, Tuning.ReferenceRateHz);
    // Displacement gain so that one substep at the reference rate reproduces the VRM update exactly.
    const f32 ForceGain = SubDt * SubDt * RefHz * InvScale;
    const f32 RetentionExponent = SubDt * RefHz;
    const f32 MaxInertia = std::max(0.0f, Tuning.MaxTailSpeedMps) * SubDt * InvScale;
    const f32 StiffnessMul = Tuning.StiffnessScale * Input.StiffnessScale;
    const f32 GravityMul = Tuning.GravityScale * Input.GravityScale;
    const f32 DragMul = Tuning.DragScale * Input.DragScale;
    const f32 WindMul = Input.WindScale;
    const bool WindActive = WindMul != 0.0f && (Tuning.Wind.Strength != 0.0f || Tuning.Wind.GustAmplitude != 0.0f);
    const core::DVec3 EntityPosD = Input.EntityWorldPos.ToDVec3();
    const bool WasInitialized = Sim.SimInitialized;
    u32 Penetrations = 0;
    u32 AngleClamps = 0;
    f32 MaxAngularSpeed = 0.0f;
    const f32 InvSubDt = (SubDt > 0.0f) ? (1.0f / SubDt) : 0.0f;
    // Share of each anchor's animated motion that carries its chains along instead of becoming swing.
    const f32 AnchorCarry = 1.0f - std::clamp(Tuning.AnchorInertiaScale * Input.AnchorInertiaScale, 0.0f, 1.0f);
    const bool AnchorCarryActive = WasInitialized && StepCount > 0u && AnchorCarry > 0.0f;

    // ---- Single parent-before-child pass: simulate spring joints, re-run FK on their descendants ---
    for (const SpringBoneRigNode& Node : Rig.Nodes) {
        const usize JIdx = Node.JointIndex;
        const i32 Parent = Skeleton.Joints[JIdx].ParentIndex;
        const core::Mat4 LocalMatrix = LocalPoses[JIdx].ToMatrix();
        const core::Mat4 RestMatrix = (Parent >= 0 && std::cmp_less(Parent, JointCount))
            ? (ModelSpaceMatrices[static_cast<usize>(Parent)] * LocalMatrix)
            : LocalMatrix;

        if (Node.SimJointIndex < 0) {
            ModelSpaceMatrices[JIdx] = RestMatrix;
            SkinningMatrices[JIdx] = RestMatrix * Skeleton.Joints[JIdx].InverseBindMatrix;
            continue;
        }

        const auto SimIdx = static_cast<usize>(Node.SimJointIndex);
        const SpringBoneSimJoint& Joint = Rig.SimJoints[SimIdx];
        const core::Vec3 JointPos{RestMatrix[3]};
        // Tail in this joint's frame: walk the tail path from its deepest joint up through the animated locals.
        core::Vec3 TailLocal = Joint.VirtualTailLocal;
        for (u32 Step = Joint.TailPathCount; Step > 0u; --Step) {
            const JointLocalTransform& PathLocal = LocalPoses[Rig.TailPaths[Joint.TailPathBegin + Step - 1u]];
            const bool IsTailJoint = Step == Joint.TailPathCount && Joint.VirtualTailLocal == core::Vec3{0.0f};
            TailLocal = IsTailJoint ? PathLocal.Translation : TransformPoint(PathLocal.ToMatrix(), TailLocal);
        }
        const core::Vec3 RestTail = TransformPoint(RestMatrix, TailLocal);
        const core::Vec3 RestVec = RestTail - JointPos;
        const f32 Length = glm::length(RestVec);
        if (!std::isfinite(Length) || Length <= MinBoneLength) {
            if (CommitState) {
                Sim.CurrentTails[SimIdx] = JointPos;
                Sim.PrevTails[SimIdx] = JointPos;
                Sim.PrevJointHeads[SimIdx] = JointPos;
                Sim.PrevRestTails[SimIdx] = RestTail;
            }
            PoseDrivenColliders(Joint, JIdx, RestMatrix);
            ModelSpaceMatrices[JIdx] = RestMatrix;
            SkinningMatrices[JIdx] = RestMatrix * Skeleton.Joints[JIdx].InverseBindMatrix;
            continue;
        }
        const core::Vec3 RestDirection = RestVec / Length;

        core::Vec3 Current = Sim.CurrentTails[SimIdx];
        core::Vec3 Prev = Sim.PrevTails[SimIdx];
        if (!WasInitialized || !IsFiniteVec3(Current) || !IsFiniteVec3(Prev)) {
            Current = RestTail;
            Prev = RestTail;
        }
        core::Vec3 PrevHead = Sim.PrevJointHeads[SimIdx];
        core::Vec3 PrevRestTail = Sim.PrevRestTails[SimIdx];
        if (!WasInitialized || !IsFiniteVec3(PrevHead) || !IsFiniteVec3(PrevRestTail)) {
            PrevHead = JointPos;
            PrevRestTail = RestTail;
        }

        if (StepCount > 0u) {
            core::Vec3 Force = InvEntityRot * (Joint.GravityDir * (Joint.GravityPower * GravityMul));
            if (WindActive) {
                const core::Vec3 WorldOffset = EntityRot * (JointPos * EntityScale);
                const core::DVec3 JointWorld{
                    EntityPosD.x + static_cast<f64>(WorldOffset.x),
                    EntityPosD.y + static_cast<f64>(WorldOffset.y),
                    EntityPosD.z + static_cast<f64>(WorldOffset.z),
                };
                Force +=
                    InvEntityRot * (EvaluateSpringBoneWind(Tuning.Wind, Input.SimTimeSeconds, JointWorld) * WindMul);
            }
            const core::Vec3 ForceStep = Force * ForceGain;
            const f32 StiffnessStep = Joint.Stiffness * StiffnessMul * ForceGain;
            const f32 InvStepCount = 1.0f / static_cast<f32>(StepCount);
            const f32 Retention = std::pow(std::clamp(1.0f - Joint.DragForce * DragMul, 0.0f, 1.0f), RetentionExponent);
            const f32 HitRadius = Joint.HitRadius * Tuning.HitRadiusScale;
            const bool HasAngleLimit = Joint.MaxAngleRad > 0.0f;
            const f32 PullStep =
                Joint.PosePull > 0.0f ? 1.0f - std::pow(1.0f - Joint.PosePull, RetentionExponent) : 0.0f;
            const f32 CosMaxAngle = HasAngleLimit ? std::cos(Joint.MaxAngleRad) : -1.0f;

            // Average swing of the side neighbors: already solved this tick, or the last tick's for the rest.
            const bool Linked = Joint.SideCount > 0u;
            core::Vec3 SideSwing{0.0f};
            if (Linked && WasInitialized) {
                for (u32 Side = 0; Side < Joint.SideCount; ++Side) {
                    const usize SideIdx = Rig.SideJoints[Joint.SideBegin + Side];
                    SideSwing += Sim.CurrentTails[SideIdx] - Sim.PrevRestTails[SideIdx];
                }
                SideSwing /= static_cast<f32>(Joint.SideCount);
            }
            const f32 SideStep = (Linked && WasInitialized && IsFiniteVec3(SideSwing))
                ? 1.0f - std::pow(1.0f - std::clamp(Tuning.SideShare, 0.0f, 1.0f), RetentionExponent)
                : 0.0f;

            // The anchor's motion over this tick, interpolated like the joint heads below.
            bool CarryThisJoint = AnchorCarryActive && Joint.AnchorIndex >= 0;
            core::Vec3 AnchorPosStart{0.0f};
            core::Vec3 AnchorPosEnd{0.0f};
            core::Quat AnchorRotStart{1.0f, 0.0f, 0.0f, 0.0f};
            core::Quat AnchorRotEnd{1.0f, 0.0f, 0.0f, 0.0f};
            if (CarryThisJoint) {
                const auto AnchorIdx = static_cast<usize>(Joint.AnchorIndex);
                const core::Mat4& AnchorMatrix = ModelSpaceMatrices[Rig.AnchorJoints[AnchorIdx]];
                AnchorPosStart = Sim.PrevAnchorPositions[AnchorIdx];
                AnchorRotStart = Sim.PrevAnchorRotations[AnchorIdx];
                AnchorPosEnd = core::Vec3{AnchorMatrix[3]};
                AnchorRotEnd = MatrixRotation(AnchorMatrix);
                if (glm::dot(AnchorRotStart, AnchorRotEnd) < 0.0f) {
                    AnchorRotEnd = -AnchorRotEnd;
                }
                CarryThisJoint = IsFiniteVec3(AnchorPosStart) && IsFiniteVec3(AnchorPosEnd) &&
                    (AnchorPosStart != AnchorPosEnd || AnchorRotStart != AnchorRotEnd);
            }

            for (u32 Step = 0; Step < StepCount; ++Step) {
                // The animated joint and colliders move linearly from the last tick's pose to this one across
                // the substeps (the last substep lands exactly on this tick's pose).
                const bool LastStep = Step + 1u == StepCount;
                const f32 Alpha = LastStep ? 1.0f : static_cast<f32>(Step + 1u) * InvStepCount;
                const core::Vec3 Head = LastStep ? JointPos : glm::mix(PrevHead, JointPos, Alpha);
                core::Vec3 StepRestDirection = RestDirection;
                if (!LastStep) {
                    const core::Vec3 StepRestVec = glm::mix(PrevRestTail, RestTail, Alpha) - Head;
                    const f32 StepRestLenSq = glm::dot(StepRestVec, StepRestVec);
                    if (std::isfinite(StepRestLenSq) && StepRestLenSq > MinBoneLength * MinBoneLength) {
                        StepRestDirection = StepRestVec / std::sqrt(StepRestLenSq);
                    }
                }
                if (CarryThisJoint) {
                    // Move both tails by AnchorCarry of the anchor's step motion: that much of the body motion
                    // carries the chain rigidly (velocity rotates along), only the rest is left behind as swing.
                    const f32 StartAlpha = static_cast<f32>(Step) * InvStepCount;
                    const core::Vec3 PivotStart = glm::mix(AnchorPosStart, AnchorPosEnd, StartAlpha);
                    const core::Vec3 PivotEnd = glm::mix(AnchorPosStart, AnchorPosEnd, Alpha);
                    const core::Quat StepRot = glm::normalize(
                        glm::slerp(AnchorRotStart, AnchorRotEnd, Alpha) *
                        glm::conjugate(glm::slerp(AnchorRotStart, AnchorRotEnd, StartAlpha))
                    );
                    const core::Quat CarryRot =
                        glm::normalize(glm::slerp(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, StepRot, AnchorCarry));
                    const core::Vec3 CarryShift = (PivotEnd - PivotStart) * AnchorCarry;
                    Current = PivotStart + CarryRot * (Current - PivotStart) + CarryShift;
                    Prev = PivotStart + CarryRot * (Prev - PivotStart) + CarryShift;
                }
                core::Vec3 Next = Head + StepRestDirection * Length;
                if (Joint.Locked) {
                    // Head back to the animated pose no faster than the tail speed cap: a rod held off the body
                    // stays on the side it came from instead of being thrown through a collider it cannot clear.
                    const core::Vec3 Toward = Next - Current;
                    const f32 TowardLen = glm::length(Toward);
                    if (TowardLen > MaxInertia) {
                        Next = ConstrainLength(
                            Current + Toward * (MaxInertia / TowardLen),
                            Head,
                            Length,
                            StepRestDirection
                        );
                    }
                } else {
                    core::Vec3 Inertia = (Current - Prev) * Retention;
                    const f32 InertiaLen = glm::length(Inertia);
                    if (InertiaLen > MaxInertia) {
                        Inertia *= (InertiaLen > 0.0f) ? (MaxInertia / InertiaLen) : 0.0f;
                    }
                    core::Vec3 Moved = Current + Inertia + ForceStep + StepRestDirection * StiffnessStep;
                    // KawaiiPhysics-style pull: close a share of the gap to the animated pose (after integration).
                    Moved += (Head + StepRestDirection * Length - Moved) * PullStep;
                    Next = ConstrainLength(Moved, Head, Length, StepRestDirection);
                }
                if (SideStep > 0.0f) {
                    const core::Vec3 Swing = Next - (Head + StepRestDirection * Length);
                    Next = ConstrainLength(Next + (SideSwing - Swing) * SideStep, Head, Length, StepRestDirection);
                }
                if (Linked && HasAngleLimit &&
                    ClampSwingAngle(Head, Length, StepRestDirection, Joint.MaxAngleRad, CosMaxAngle, Next)) {
                    ++AngleClamps;
                }
                if (Joint.ColliderRefCount > 0u) {
                    for (u32 Iter = 0; Iter < Tuning.CollisionIterations; ++Iter) {
                        for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
                            const u32 ColliderIdx = Rig.ColliderRefs[Joint.ColliderRefBegin + Ref];
                            const SpringBoneModelCollider& EndCollider = Sim.ModelColliders[ColliderIdx];
                            SpringBoneModelCollider StepCollider = EndCollider;
                            if (!LastStep) {
                                const SpringBoneModelCollider& StartCollider = Sim.PrevModelColliders[ColliderIdx];
                                StepCollider.PointA = glm::mix(StartCollider.PointA, EndCollider.PointA, Alpha);
                                StepCollider.PointB = glm::mix(StartCollider.PointB, EndCollider.PointB, Alpha);
                                StepCollider.Radius = glm::mix(StartCollider.Radius, EndCollider.Radius, Alpha);
                            }
                            // Shrink the collider by the bind-pose overlap: first from the joint's hit radius,
                            // then from the collider itself.
                            // Linked strands clear the whole collider: their neighbors hold the cloth out with them.
                            const f32 Allowance =
                                Linked ? 0.0f : Rig.ColliderAllowances[Joint.ColliderAllowanceBegin + Ref];
                            const f32 StepHitRadius = std::max(0.0f, HitRadius - Allowance);
                            StepCollider.Radius =
                                std::max(0.0f, StepCollider.Radius - std::max(0.0f, Allowance - HitRadius));
                            if (Joint.Locked) {
                                // A rod collides along its whole length: push its point closest to the collider
                                // out and swing the rod about its head by the same rotation.
                                const f32 Param =
                                    ClosestParamToSegment(Head, Next, StepCollider.PointA, StepCollider.PointB);
                                const f32 ProbeLength = Length * Param;
                                core::Vec3 Probe = Head + (Next - Head) * Param;
                                if (Param > MinRodContactParam && ProbeLength > MinBoneLength &&
                                    ResolveColliderOnBoneSphere(
                                        StepCollider,
                                        StepHitRadius,
                                        Head,
                                        ProbeLength,
                                        StepRestDirection,
                                        false,
                                        Probe
                                    )) {
                                    Next = Head + (Probe - Head) * (Length / ProbeLength);
                                    ++Penetrations;
                                }
                            } else if (
                                ResolveColliderOnBoneSphere(
                                    StepCollider,
                                    StepHitRadius,
                                    Head,
                                    Length,
                                    StepRestDirection,
                                    true,
                                    Next
                                )
                            ) {
                                ++Penetrations;
                            }
                        }
                    }
                }
                // The MMD joint limit wins over colliders (applied last, like a hard joint stop), except on linked
                // strands.
                if (HasAngleLimit && !Joint.Locked && !Linked &&
                    ClampSwingAngle(Head, Length, StepRestDirection, Joint.MaxAngleRad, CosMaxAngle, Next)) {
                    ++AngleClamps;
                }
                const f32 CosStep = std::clamp(glm::dot(Next - Head, Current - Head) / (Length * Length), -1.0f, 1.0f);
                const f32 AngularSpeed = std::acos(CosStep) * InvSubDt;
                if (std::isfinite(AngularSpeed)) {
                    MaxAngularSpeed = std::max(MaxAngularSpeed, AngularSpeed);
                }
                Prev = Current;
                Current = Next;
            }
        } else {
            // Paused / zero-dt evaluation: hold the current swing on top of the refreshed pose. Tails that
            // already sit on the bone are used as is (re-normalizing is not bit-idempotent), so evaluating
            // an unchanged pose again reproduces the last tick's matrices exactly.
            const f32 HeldLength = glm::length(Current - JointPos);
            if (!(std::abs(HeldLength - Length) <= Length * 1.0e-4f)) {
                Current = ConstrainLength(Current, JointPos, Length, RestDirection);
            }
        }

        if (!IsFiniteVec3(Current)) {
            Current = RestTail;
            Prev = RestTail;
        }
        if (CommitState) {
            Sim.CurrentTails[SimIdx] = Current;
            Sim.PrevTails[SimIdx] = Prev;
            Sim.PrevJointHeads[SimIdx] = JointPos;
            Sim.PrevRestTails[SimIdx] = RestTail;
        }

        const core::Vec3 SwingDirection = (Current - JointPos) / Length;
        const core::Quat Swing = RotationBetween(RestDirection, glm::normalize(SwingDirection));
        core::Mat4 NewMatrix = RestMatrix;
        NewMatrix[0] = core::Vec4{Swing * core::Vec3{RestMatrix[0]}, 0.0f};
        NewMatrix[1] = core::Vec4{Swing * core::Vec3{RestMatrix[1]}, 0.0f};
        NewMatrix[2] = core::Vec4{Swing * core::Vec3{RestMatrix[2]}, 0.0f};
        PoseDrivenColliders(Joint, JIdx, NewMatrix);
        ModelSpaceMatrices[JIdx] = NewMatrix;
        SkinningMatrices[JIdx] = NewMatrix * Skeleton.Joints[JIdx].InverseBindMatrix;
    }

    if (CommitState) {
        std::ranges::copy(Sim.ModelColliders, Sim.PrevModelColliders.begin());
        for (usize AnchorIdx = 0; AnchorIdx < Rig.AnchorJoints.size(); ++AnchorIdx) {
            const core::Mat4& AnchorMatrix = ModelSpaceMatrices[Rig.AnchorJoints[AnchorIdx]];
            Sim.PrevAnchorPositions[AnchorIdx] = core::Vec3{AnchorMatrix[3]};
            Sim.PrevAnchorRotations[AnchorIdx] = MatrixRotation(AnchorMatrix);
        }
        Sim.SimInitialized = true;
        Sim.LastPenetrations = Penetrations;
        Sim.LastAngleClamps = AngleClamps;
        Sim.LastMaxAngularSpeedRadPerSec = MaxAngularSpeed;
    }
    Sim.LastSubsteps = StepCount;
}

}  // namespace plana::anim
