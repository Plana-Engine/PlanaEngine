#include "plana/anim/SpringBoneSolver.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <optional>
#include <utility>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"

namespace plana::anim {

namespace {

// ---- Tuning JSON ----------------------------------------------------------------------------------

core::Json SerializeParamsToJson(const SpringBoneTuningParams& Params) {
    return core::Json{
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
             {"clamp_speed_mps", Params.InertiaClampSpeedMps},
             {"clamp_turn_rate_deg_per_sec", Params.InertiaClampTurnRateDegPerSec},
             {"teleport_reset_speed_mps", Params.TeleportResetSpeedMps},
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

core::Result<void> ReadFloatField(
    const core::Json& Object,
    const char* Section,
    const char* Key,
    f32 MinValue,
    f32 MaxValue,
    f32& InOutValue
) {
    const auto It = Object.Find(Key);
    if (It == nullptr) {
        return {};
    }
    if (!It->IsNumber()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::string("spring_bone: '") + Section + "." + Key + "' must be a number"
        );
    }
    const auto Value = static_cast<f32>(It->AsF64().value_or(0.0));
    if (!std::isfinite(Value)) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::string("spring_bone: '") + Section + "." + Key + "' must be finite"
        );
    }
    InOutValue = std::clamp(Value, MinValue, MaxValue);
    return {};
}

core::Result<void> ReadUintField(
    const core::Json& Object,
    const char* Section,
    const char* Key,
    u32 MinValue,
    u32 MaxValue,
    u32& InOutValue
) {
    const auto It = Object.Find(Key);
    if (It == nullptr) {
        return {};
    }
    if (!It->IsInteger()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::string("spring_bone: '") + Section + "." + Key + "' must be an integer"
        );
    }
    const i64 Value = It->AsI64().value_or(0);
    InOutValue = static_cast<u32>(std::clamp<i64>(Value, static_cast<i64>(MinValue), static_cast<i64>(MaxValue)));
    return {};
}

// The object at Root[Key], nullptr when Root has no Key; fails when Key holds something else.
core::Result<const core::Json*> FindSection(const core::Json& Root, const char* Key) {
    const auto It = Root.Find(Key);
    if (It == nullptr) {
        return nullptr;
    }
    if (!It->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::string("spring_bone: '") + Key + "' must be an object");
    }
    return It;
}

// Reads the fields of one section in order and keeps the first failure; later reads are skipped after it.
class SectionReader final {
public:
    void Float(const core::Json& Object, const char* Section, const char* Key, f32 MinValue, f32 MaxValue, f32& Value) {
        if (Failure.has_value()) {
            return;
        }
        if (core::Result<void> Read = ReadFloatField(Object, Section, Key, MinValue, MaxValue, Value); !Read) {
            Failure = std::move(Read).error();
        }
    }
    void Uint(const core::Json& Object, const char* Section, const char* Key, u32 MinValue, u32 MaxValue, u32& Value) {
        if (Failure.has_value()) {
            return;
        }
        if (core::Result<void> Read = ReadUintField(Object, Section, Key, MinValue, MaxValue, Value); !Read) {
            Failure = std::move(Read).error();
        }
    }
    // The section at Root[Key] (nullptr when absent or after a failure).
    [[nodiscard]] const core::Json* Find(const core::Json& Root, const char* Key) {
        if (Failure.has_value()) {
            return nullptr;
        }
        core::Result<const core::Json*> Found = FindSection(Root, Key);
        if (!Found) {
            Failure = std::move(Found).error();
            return nullptr;
        }
        return *Found;
    }
    void Fail(std::string Message) {
        if (!Failure.has_value()) {
            Failure = core::Error{.Code = core::ErrorCode::InvalidData, .Message = std::move(Message)};
        }
    }
    [[nodiscard]] const std::optional<core::Error>& GetFailure() const noexcept {
        return Failure;
    }

private:
    std::optional<core::Error> Failure;
};

core::Result<SpringBoneTuningParams> ParseParamsFromJson(const core::Json& Root) {
    if (!Root.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "spring_bone: root must be a JSON object");
    }
    SpringBoneTuningParams Parsed{};

    if (const auto It = Root.Find("enabled"); It != nullptr) {
        if (!It->IsBool()) {
            return core::Fail(core::ErrorCode::InvalidData, "spring_bone: 'enabled' must be a boolean");
        }
        Parsed.Enabled = It->AsBool().value_or(false);
    }

    SectionReader Reader;
    if (const core::Json* Solver = Reader.Find(Root, "solver"); Solver != nullptr) {
        Reader.Uint(*Solver, "solver", "substeps", 1u, 8u, Parsed.Substeps);
        Reader.Uint(*Solver, "solver", "max_catch_up_ticks", 1u, 8u, Parsed.MaxCatchUpTicks);
        Reader.Uint(*Solver, "solver", "collision_iterations", 0u, 8u, Parsed.CollisionIterations);
        Reader.Uint(*Solver, "solver", "max_joints_per_entity", 0u, 4096u, Parsed.MaxJointsPerEntity);
        Reader.Float(*Solver, "solver", "reference_rate_hz", 1.0f, 1000.0f, Parsed.ReferenceRateHz);
    }
    if (const core::Json* Multipliers = Reader.Find(Root, "multipliers"); Multipliers != nullptr) {
        Reader.Float(*Multipliers, "multipliers", "stiffness", 0.0f, 10.0f, Parsed.StiffnessScale);
        Reader.Float(*Multipliers, "multipliers", "gravity", -10.0f, 10.0f, Parsed.GravityScale);
        Reader.Float(*Multipliers, "multipliers", "drag", 0.0f, 10.0f, Parsed.DragScale);
        Reader.Float(*Multipliers, "multipliers", "hit_radius", 0.0f, 10.0f, Parsed.HitRadiusScale);
        Reader.Float(*Multipliers, "multipliers", "side_share", 0.0f, 1.0f, Parsed.SideShare);
    }
    if (const core::Json* Inertia = Reader.Find(Root, "inertia"); Inertia != nullptr) {
        Reader.Float(*Inertia, "inertia", "clamp_speed_mps", 0.0f, 1.0e4f, Parsed.InertiaClampSpeedMps);
        Reader.Float(
            *Inertia,
            "inertia",
            "clamp_turn_rate_deg_per_sec",
            0.0f,
            1.0e5f,
            Parsed.InertiaClampTurnRateDegPerSec
        );
        Reader.Float(*Inertia, "inertia", "teleport_reset_speed_mps", 0.0f, 1.0e8f, Parsed.TeleportResetSpeedMps);
        Reader.Float(*Inertia, "inertia", "max_tail_speed_mps", 0.01f, 1000.0f, Parsed.MaxTailSpeedMps);
        Reader.Float(*Inertia, "inertia", "anchor_inertia_scale", 0.0f, 1.0f, Parsed.AnchorInertiaScale);
    }
    if (const core::Json* Wind = Reader.Find(Root, "wind"); Wind != nullptr) {
        if (const auto DirectionIt = Wind->Find("direction"); DirectionIt != nullptr) {
            if (!DirectionIt->IsArray() || DirectionIt->Size() != 3u || !(*DirectionIt)[0].IsNumber() ||
                !(*DirectionIt)[1].IsNumber() || !(*DirectionIt)[2].IsNumber()) {
                Reader.Fail("spring_bone: 'wind.direction' must be an array of 3 numbers");
            } else {
                const core::Vec3 Direction{
                    static_cast<f32>((*DirectionIt)[0].AsF64().value_or(0.0)),
                    static_cast<f32>((*DirectionIt)[1].AsF64().value_or(0.0)),
                    static_cast<f32>((*DirectionIt)[2].AsF64().value_or(0.0)),
                };
                if (!std::isfinite(Direction.x) || !std::isfinite(Direction.y) || !std::isfinite(Direction.z)) {
                    Reader.Fail("spring_bone: 'wind.direction' must be finite");
                } else {
                    Parsed.Wind.Direction = Direction;
                }
            }
        }
        Reader.Float(*Wind, "wind", "strength", -100.0f, 100.0f, Parsed.Wind.Strength);
        Reader.Float(*Wind, "wind", "gust_amplitude", 0.0f, 100.0f, Parsed.Wind.GustAmplitude);
        Reader.Float(*Wind, "wind", "gust_frequency_hz", 0.0f, 100.0f, Parsed.Wind.GustFrequencyHz);
        Reader.Float(*Wind, "wind", "spatial_phase_per_m", 0.0f, 1000.0f, Parsed.Wind.SpatialPhasePerMeter);
    }
    if (Reader.GetFailure().has_value()) {
        return core::Fail(*Reader.GetFailure());
    }
    return Parsed;
}

// ---- Solver math ----------------------------------------------------------------------------------

constexpr f32 MinBoneLength = 1.0e-6f;
// Locked rods ignore contacts this close to their head (as a share of the rod): swinging the whole rod to clear a
// collider at its pivot would throw the far end around.
constexpr f32 MinRodContactParam = 0.1f;

[[nodiscard]] core::Vec3 TransformPoint(const core::Mat4& Matrix, const core::Vec3& Point) noexcept {
    return core::Vec3{Matrix * core::Vec4{Point, 1.0f}};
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

// Projects Tail back onto the bone-length sphere around JointPosition.
[[nodiscard]] core::Vec3 ConstrainLength(
    const core::Vec3& Tail,
    const core::Vec3& JointPosition,
    f32 Length,
    const core::Vec3& FallbackDirection
) noexcept {
    const core::Vec3 Delta = Tail - JointPosition;
    const f32 LengthSquared = glm::dot(Delta, Delta);
    if (!std::isfinite(LengthSquared) || LengthSquared <= 1.0e-12f) {
        return JointPosition + FallbackDirection * Length;
    }
    return JointPosition + Delta * (Length / std::sqrt(LengthSquared));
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

// Moves a tail that already lies on the bone-length sphere around JointPosition out of a collider while
// staying on that sphere (exact for spheres; capsules converge over the collision iterations).
// Returns true when the tail was inside the collider and got moved.
bool ResolveColliderOnBoneSphere(
    const SpringBoneModelCollider& Collider,
    f32 JointHitRadius,
    const core::Vec3& JointPosition,
    f32 Length,
    const core::Vec3& FallbackDirection,
    bool AllowFlip,
    core::Vec3& InOutTail
) noexcept {
    core::Vec3 Closest = Collider.PointA;
    if (Collider.IsCapsule) {
        const core::Vec3 Segment = Collider.PointB - Collider.PointA;
        const f32 SegmentLengthSquared = glm::dot(Segment, Segment);
        if (SegmentLengthSquared > 1.0e-12f) {
            const f32 Param =
                std::clamp(glm::dot(InOutTail - Collider.PointA, Segment) / SegmentLengthSquared, 0.0f, 1.0f);
            Closest = Collider.PointA + Segment * Param;
        }
    }
    const f32 MinDistance = Collider.Radius + JointHitRadius;
    const core::Vec3 Delta = InOutTail - Closest;
    if (MinDistance <= 0.0f || glm::dot(Delta, Delta) >= MinDistance * MinDistance) {
        return false;
    }

    const core::Vec3 ToCollider = Closest - JointPosition;
    const f32 CenterDistance = glm::length(ToCollider);
    if (CenterDistance <= 1.0e-6f) {
        // Collider centered on the joint itself: every tail direction is equally (in)valid.
        return false;
    }
    const core::Vec3 Axis = ToCollider / CenterDistance;
    // Tail directions with cos(angle to Axis) <= CosLimit are outside the collider.
    const f32 CosLimit = (Length * Length + CenterDistance * CenterDistance - MinDistance * MinDistance) /
        (2.0f * Length * CenterDistance);
    if (CosLimit >= 1.0f) {
        return false;
    }
    if (CosLimit <= -1.0f) {
        // The whole bone sphere is inside the collider: point straight away from it (when allowed).
        if (!AllowFlip) {
            return false;
        }
        InOutTail = JointPosition - Axis * Length;
        return true;
    }
    const core::Vec3 TailDirection = (InOutTail - JointPosition) / Length;
    const f32 CosTail = glm::dot(TailDirection, Axis);
    core::Vec3 Perpendicular = TailDirection - Axis * CosTail;
    f32 PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
    if (PerpendicularLengthSquared <= 1.0e-10f) {
        Perpendicular = FallbackDirection - Axis * glm::dot(FallbackDirection, Axis);
        PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
        if (PerpendicularLengthSquared <= 1.0e-10f) {
            Perpendicular = glm::cross(Axis, core::Vec3{0.0f, 1.0f, 0.0f});
            PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
            if (PerpendicularLengthSquared <= 1.0e-10f) {
                Perpendicular = glm::cross(Axis, core::Vec3{1.0f, 0.0f, 0.0f});
                PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
            }
        }
    }
    Perpendicular /= std::sqrt(PerpendicularLengthSquared);
    const f32 SinLimit = std::sqrt(std::max(0.0f, 1.0f - CosLimit * CosLimit));
    InOutTail = JointPosition + (Axis * CosLimit + Perpendicular * SinLimit) * Length;
    return true;
}

// Pulls a tail on the bone-length sphere back inside the cone of half angle MaxAngle around RestDirection.
// Returns true when the tail was outside the cone.
bool ClampSwingAngle(
    const core::Vec3& JointPosition,
    f32 Length,
    const core::Vec3& RestDirection,
    f32 MaxAngle,
    f32 CosMaxAngle,
    core::Vec3& InOutTail
) noexcept {
    const core::Vec3 TailDirection = (InOutTail - JointPosition) / Length;
    const f32 CosTail = glm::dot(TailDirection, RestDirection);
    if (CosTail >= CosMaxAngle) {
        return false;
    }
    core::Vec3 Perpendicular = TailDirection - RestDirection * CosTail;
    f32 PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
    if (PerpendicularLengthSquared <= 1.0e-10f) {
        // Tail flipped straight back: any side works; pick one deterministically.
        Perpendicular = glm::cross(RestDirection, core::Vec3{0.0f, 1.0f, 0.0f});
        PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
        if (PerpendicularLengthSquared <= 1.0e-10f) {
            Perpendicular = glm::cross(RestDirection, core::Vec3{1.0f, 0.0f, 0.0f});
            PerpendicularLengthSquared = glm::dot(Perpendicular, Perpendicular);
        }
    }
    Perpendicular /= std::sqrt(PerpendicularLengthSquared);
    InOutTail = JointPosition + (RestDirection * CosMaxAngle + Perpendicular * std::sin(MaxAngle)) * Length;
    return true;
}

}  // namespace

// ---- SpringBoneTuningStore ------------------------------------------------------------------------

bool SpringBoneTuningStore::LoadFromFile(const platform::VirtualFileSystem& Vfs, std::string_view LogicalPath) {
    std::string Text;
    if (!Vfs.ReadText(LogicalPath, Text)) {
        return false;
    }
    return FromJsonText(Text);
}

bool SpringBoneTuningStore::FromJsonText(std::string_view JsonText) {
    const core::Json Root = core::Json::Parse(JsonText).value_or(core::Json());
    return FromJson(Root).has_value();
}

core::Result<void> SpringBoneTuningStore::FromJson(const core::Json& Root) {
    core::Result<SpringBoneTuningParams> Parsed = ParseParamsFromJson(Root);
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error());
    }
    Params = *Parsed;
    ++Revision;
    return {};
}

core::Result<void> SpringBoneTuningStore::SaveToFile(
    platform::VirtualFileSystem& Vfs,
    std::string_view LogicalPath
) const {
    const std::string Dump = core::ToCanonicalJsonText(SerializeParamsToJson(Params));
    return Vfs.WriteTextAtomic(LogicalPath, Dump);
}

core::Result<void> SpringBoneTuningStore::PatchFromJson(const core::Json& Patch) {
    if (!Patch.IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, "spring_bone: patch must be a JSON object");
    }
    core::Json Merged = SerializeParamsToJson(Params);
    Merged.MergePatch(Patch);
    core::Result<SpringBoneTuningParams> Parsed = ParseParamsFromJson(Merged);
    if (!Parsed) {
        return core::Fail(std::move(Parsed).error());
    }
    Params = *Parsed;
    ++Revision;
    return {};
}

void SpringBoneTuningStore::ResetDefaults() {
    Params = SpringBoneTuningParams{};
    ++Revision;
}

core::Json SpringBoneTuningStore::Inspect() const {
    core::Json Out = SerializeParamsToJson(Params);
    Out["revision"] = Revision;
    return Out;
}

// ---- Solver ---------------------------------------------------------------------------------------

core::Vec3 EvaluateSpringBoneWind(
    const SpringBoneWindParams& Wind,
    f64 SimTimeSec,
    const core::DVec3& WorldPosition
) noexcept {
    const f32 DirectionLengthSquared = glm::dot(Wind.Direction, Wind.Direction);
    if (!std::isfinite(DirectionLengthSquared) || DirectionLengthSquared <= 1.0e-12f) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const core::Vec3 Direction = Wind.Direction / std::sqrt(DirectionLengthSquared);
    f32 Gust = 0.0f;
    if (Wind.GustAmplitude != 0.0f) {
        // Travelling wave along the wind direction; the fixed inharmonic overtone only shapes the gust
        // profile (keeps it from reading as a pure sine) and is intentionally not a balance parameter.
        constexpr f64 TwoPi = 2.0 * std::numbers::pi_v<f64>;
        const f64 Along = WorldPosition.x * static_cast<f64>(Direction.x) +
            WorldPosition.y * static_cast<f64>(Direction.y) + WorldPosition.z * static_cast<f64>(Direction.z);
        const f64 Phase = TwoPi * static_cast<f64>(Wind.GustFrequencyHz) * SimTimeSec -
            static_cast<f64>(Wind.SpatialPhasePerMeter) * Along;
        const f64 Wave = (std::sin(Phase) + 0.5 * std::sin(2.3 * Phase + 1.7)) / 1.5;
        Gust = std::isfinite(Wave) ? static_cast<f32>(Wave) : 0.0f;
    }
    return Direction * (Wind.Strength + Wind.GustAmplitude * Gust);
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void BuildSpringBoneRig(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDescription& Description,
    u32 MaxJoints,
    SpringBoneRig& OutRig
) {
    OutRig = SpringBoneRig{};
    OutRig.RigBuilt = true;
    const usize JointCount = Skeleton.Joints.size();
    if (JointCount == 0 || Description.Springs.empty()) {
        return;
    }

    const auto ResolveJoint = [&](const std::string& Name, i32 CachedIndex) -> i32 {
        if (IsValidJointIndex(CachedIndex, JointCount) &&
            (Name.empty() || Skeleton.Joints[static_cast<usize>(CachedIndex)].Name == Name)) {
            return CachedIndex;
        }
        return Name.empty() ? -1 : Skeleton.FindJointIndexByName(Name);
    };

    // Colliders (unresolvable ones are dropped).
    std::vector<i32> ColliderRemap(Description.Colliders.size(), -1);
    for (usize Index = 0; Index < Description.Colliders.size(); ++Index) {
        const asset::SpringBoneColliderDescription& Source = Description.Colliders[Index];
        const i32 JointIndex = ResolveJoint(Source.JointName, Source.JointIndex);
        if (JointIndex < 0 || !std::isfinite(Source.Radius) || !core::IsFiniteVec3(Source.Offset) ||
            !core::IsFiniteVec3(Source.Tail)) {
            continue;
        }
        SpringBoneRigCollider Destination{};
        Destination.JointIndex = static_cast<u32>(JointIndex);
        Destination.IsCapsule = (Source.Shape == asset::SpringBoneColliderShape::Capsule);
        Destination.Offset = Source.Offset;
        Destination.Tail = Destination.IsCapsule ? Source.Tail : Source.Offset;
        Destination.Radius = std::max(0.0f, Source.Radius);
        ColliderRemap[Index] = static_cast<i32>(OutRig.Colliders.size());
        OutRig.Colliders.push_back(Destination);
    }

    std::vector<i32> SimIndexOfJoint(JointCount, -1);
    std::vector<u32> Chain;
    for (const asset::SpringBoneSpringDescription& Spring : Description.Springs) {
        // Flatten this spring's collider groups into one de-duplicated reference range.
        const auto RefBegin = static_cast<u32>(OutRig.ColliderRefs.size());
        for (const u32 GroupIndex : Spring.ColliderGroupIndices) {
            if (GroupIndex >= Description.ColliderGroups.size()) {
                continue;
            }
            for (const u32 RawCollider : Description.ColliderGroups[GroupIndex].ColliderIndices) {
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
        for (const asset::SpringBoneJointDescription& Source : Spring.Joints) {
            const i32 JointIndex = ResolveJoint(Source.JointName, Source.JointIndex);
            if (JointIndex < 0 || SimIndexOfJoint[static_cast<usize>(JointIndex)] >= 0 ||
                (!Chain.empty() &&
                 std::cmp_not_equal(Skeleton.Joints[static_cast<usize>(JointIndex)].ParentIndex, Chain.back()))) {
                break;
            }
            Chain.push_back(static_cast<u32>(JointIndex));
        }
        const usize Count = Chain.size();
        const bool HasVirtualTail = Count == Spring.Joints.size() && core::IsFiniteVec3(Spring.EndTailLocalOffset) &&
            glm::dot(Spring.EndTailLocalOffset, Spring.EndTailLocalOffset) > MinBoneLength * MinBoneLength;
        bool AnySimulated = false;
        for (usize Index = 0; Index < Count; ++Index) {
            const asset::SpringBoneJointDescription& Source = Spring.Joints[Index];
            const bool IsLast = (Index + 1u == Count);
            if (IsLast && !HasVirtualTail) {
                break;
            }
            // A rigid joint keeps its animated pose relative to its parent: the previous swinging joint carries it.
            // A chain that is rigid all the way down becomes one locked rod when it has colliders, so they can still
            // push it aside; otherwise the animated parent carries a rigid run at the chain root.
            const bool Locked = Source.Rigid && Index == 0u && RefCount > 0u &&
                std::all_of(Spring.Joints.begin(),
                            Spring.Joints.begin() + static_cast<std::ptrdiff_t>(Count - 1u),
                            [](const asset::SpringBoneJointDescription& Joint) {
                                return Joint.Rigid;
                            });
            if (Source.Rigid && !Locked) {
                continue;
            }
            if (OutRig.SimJoints.size() >= MaxJoints) {
                ++OutRig.JointsOverBudget;
                continue;
            }
            SpringBoneSimJoint Destination{};
            Destination.JointIndex = Chain[Index];
            // The tail is the next swinging joint; rigid joints up to it swing along with this one. Past the last
            // swinging joint the tail is the chain's end: its last joint, or the virtual tail below it.
            usize TailIndex = Index;
            while (TailIndex + 1u < Count && (TailIndex == Index || Spring.Joints[TailIndex].Rigid)) {
                ++TailIndex;
            }
            const bool EndsInVirtualTail =
                HasVirtualTail && (TailIndex == Index || (TailIndex + 1u == Count && Spring.Joints[TailIndex].Rigid));
            Destination.TailPathBegin = static_cast<u32>(OutRig.TailPaths.size());
            Destination.TailPathCount = static_cast<u32>(TailIndex - Index);
            OutRig.TailPaths.insert(
                OutRig.TailPaths.end(),
                Chain.begin() + static_cast<std::ptrdiff_t>(Index + 1u),
                Chain.begin() + static_cast<std::ptrdiff_t>(TailIndex + 1u)
            );
            Destination.Locked = Locked;
            Destination.VirtualTailLocal = EndsInVirtualTail ? Spring.EndTailLocalOffset : core::Vec3{0.0f, 0.0f, 0.0f};
            Destination.HitRadius = std::isfinite(Source.HitRadius) ? std::max(0.0f, Source.HitRadius) : 0.0f;
            Destination.Stiffness = std::isfinite(Source.Stiffness) ? std::max(0.0f, Source.Stiffness) : 0.0f;
            Destination.GravityPower = std::isfinite(Source.GravityPower) ? Source.GravityPower : 0.0f;
            const f32 DirectionLengthSquared = glm::dot(Source.GravityDirection, Source.GravityDirection);
            Destination.GravityDirection = (std::isfinite(DirectionLengthSquared) && DirectionLengthSquared > 1.0e-12f)
                ? (Source.GravityDirection / std::sqrt(DirectionLengthSquared))
                : core::Vec3{0.0f, -1.0f, 0.0f};
            Destination.DragForce = std::isfinite(Source.DragForce) ? std::clamp(Source.DragForce, 0.0f, 1.0f) : 0.5f;
            // Limits at or beyond pi cannot bind; store them as unlimited.
            Destination.MaxAngleRad = (std::isfinite(Source.MaxAngleRad) && Source.MaxAngleRad > 0.0f &&
                                       Source.MaxAngleRad < std::numbers::pi_v<f32>)
                ? Source.MaxAngleRad
                : 0.0f;
            Destination.PosePull = std::isfinite(Source.PosePull) ? std::clamp(Source.PosePull, 0.0f, 1.0f) : 0.0f;
            Destination.ColliderRefBegin = RefBegin;
            Destination.ColliderRefCount = RefCount;
            SimIndexOfJoint[Chain[Index]] = static_cast<i32>(OutRig.SimJoints.size());
            OutRig.SimJoints.push_back(Destination);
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

    for (const asset::SpringBoneSpringDescription& Spring : Description.Springs) {
        for (const asset::SpringBoneJointDescription& Source : Spring.Joints) {
            const i32 JointIndex =
                Source.SideJointNames.empty() ? -1 : ResolveJoint(Source.JointName, Source.JointIndex);
            const i32 SimIndex = JointIndex >= 0 ? SimIndexOfJoint[static_cast<usize>(JointIndex)] : -1;
            if (SimIndex < 0 || OutRig.SimJoints[static_cast<usize>(SimIndex)].Locked) {
                continue;
            }
            SpringBoneSimJoint& Joint = OutRig.SimJoints[static_cast<usize>(SimIndex)];
            Joint.SideBegin = static_cast<u32>(OutRig.SideJoints.size());
            for (const std::string& SideName : Source.SideJointNames) {
                const i32 SideJoint = ResolveJoint(SideName, -1);
                const i32 SideSim = SideJoint >= 0 ? SimIndexOfJoint[static_cast<usize>(SideJoint)] : -1;
                if (SideSim >= 0 && SideSim != SimIndex) {
                    OutRig.SideJoints.push_back(static_cast<u32>(SideSim));
                }
            }
            Joint.SideCount = static_cast<u32>(OutRig.SideJoints.size()) - Joint.SideBegin;
        }
    }

    // Parent-before-child ordering of every spring joint and all of their descendants.
    std::vector<u32> Depth(JointCount, 0u);
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        u32 Hops = 0;
        i32 Cursor = Skeleton.Joints[JIndex].ParentIndex;
        while (IsValidJointIndex(Cursor, JointCount) && Hops < JointCount) {
            ++Hops;
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
        Depth[JIndex] = Hops;
    }
    std::vector<u32> Order(JointCount);
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        Order[JIndex] = static_cast<u32>(JIndex);
    }
    std::ranges::sort(Order, [&Depth](u32 Lhs, u32 Rhs) {
        return (Depth[Lhs] != Depth[Rhs]) ? (Depth[Lhs] < Depth[Rhs]) : (Lhs < Rhs);
    });
    std::vector<u8> Affected(JointCount, 0u);
    for (const u32 JIndex : Order) {
        const i32 Parent = Skeleton.Joints[JIndex].ParentIndex;
        const bool ParentAffected = IsValidJointIndex(Parent, JointCount) && Affected[static_cast<usize>(Parent)] != 0u;
        if (SimIndexOfJoint[JIndex] >= 0 || ParentAffected) {
            Affected[JIndex] = 1u;
            OutRig.Nodes.push_back(SpringBoneRigNode{.JointIndex = JIndex, .SimJointIndex = SimIndexOfJoint[JIndex]});
        }
    }

    // Chain anchors: the nearest ancestor the solver never touches, so its matrix is the animated body pose.
    std::vector<i32> AnchorOfJoint(JointCount, -1);
    for (SpringBoneSimJoint& Joint : OutRig.SimJoints) {
        i32 Cursor = Skeleton.Joints[Joint.JointIndex].ParentIndex;
        for (usize Hops = 0;
             Hops < JointCount && IsValidJointIndex(Cursor, JointCount) && Affected[static_cast<usize>(Cursor)] != 0u;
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
    for (usize Index = 0; Index < OutRig.Colliders.size(); ++Index) {
        i32 Cursor = static_cast<i32>(OutRig.Colliders[Index].JointIndex);
        for (usize Hops = 0; Hops < JointCount && Cursor >= 0 && Affected[static_cast<usize>(Cursor)] != 0u; ++Hops) {
            if (SimIndexOfJoint[static_cast<usize>(Cursor)] >= 0) {
                DriverOfCollider[Index] = SimIndexOfJoint[static_cast<usize>(Cursor)];
                break;
            }
            Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex;
        }
    }
    for (usize SimIndex = 0; SimIndex < OutRig.SimJoints.size(); ++SimIndex) {
        SpringBoneSimJoint& Joint = OutRig.SimJoints[SimIndex];
        Joint.DrivenColliderBegin = static_cast<u32>(OutRig.DrivenColliders.size());
        for (usize Index = 0; Index < OutRig.Colliders.size(); ++Index) {
            if (std::cmp_equal(DriverOfCollider[Index], SimIndex)) {
                OutRig.DrivenColliders.push_back(static_cast<u32>(Index));
            }
        }
        Joint.DrivenColliderCount = static_cast<u32>(OutRig.DrivenColliders.size()) - Joint.DrivenColliderBegin;
    }
    const auto BindDistance = [&BindModel](const SpringBoneRigCollider& Collider, const core::Vec3& Point) {
        const core::Mat4& ColliderMatrix = BindModel[Collider.JointIndex];
        const core::Vec3 PointA = TransformPoint(ColliderMatrix, Collider.Offset);
        const core::Vec3 Segment = TransformPoint(ColliderMatrix, Collider.Tail) - PointA;
        const f32 SegmentLengthSquared = glm::dot(Segment, Segment);
        const f32 Param = SegmentLengthSquared > 1.0e-12f
            ? std::clamp(glm::dot(Point - PointA, Segment) / SegmentLengthSquared, 0.0f, 1.0f)
            : 0.0f;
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
            const u32 ColliderIndex = OutRig.ColliderRefs[Joint.ColliderRefBegin + Ref];
            const SpringBoneRigCollider& Collider = OutRig.Colliders[ColliderIndex];
            const i32 Driver = DriverOfCollider[ColliderIndex];
            if (Driver >= 0 &&
                (NodeRank[OutRig.SimJoints[static_cast<usize>(Driver)].JointIndex] >= NodeRank[Joint.JointIndex] ||
                 BindDistance(Collider, BindTail) > Reach)) {
                continue;
            }
            JointRefs.push_back(ColliderIndex);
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
            const f32 SegmentLengthSquared = glm::dot(Segment, Segment);
            const f32 Param = SegmentLengthSquared > 1.0e-12f
                ? std::clamp(glm::dot(Probe - PointA, Segment) / SegmentLengthSquared, 0.0f, 1.0f)
                : 0.0f;
            const f32 Overlap = Collider.Radius * glm::length(core::Vec3{ColliderMatrix[0]}) + Joint.HitRadius -
                glm::length(Probe - (PointA + Segment * Param));
            OutRig.ColliderAllowances.push_back(std::isfinite(Overlap) ? std::max(0.0f, Overlap) : 0.0f);
        }
    }
}

void PrepareSpringBoneSimulation(const SpringBoneRig& Rig, SpringBoneSimState& Sim) {
    const usize JointCount = Rig.SimJoints.size();
    if (Sim.CurrentTails.size() == JointCount && Sim.PreviousTails.size() == JointCount &&
        Sim.PreviousJointHeads.size() == JointCount && Sim.PreviousRestTails.size() == JointCount &&
        Sim.ModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousModelColliders.size() == Rig.Colliders.size() &&
        Sim.PreviousAnchorPositions.size() == Rig.AnchorJoints.size() &&
        Sim.PreviousAnchorRotations.size() == Rig.AnchorJoints.size()) {
        return;
    }
    ResetSpringBoneSimulation(Sim);
    Sim.CurrentTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousJointHeads.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousRestTails.assign(JointCount, core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.ModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PreviousModelColliders.assign(Rig.Colliders.size(), SpringBoneModelCollider{});
    Sim.PreviousAnchorPositions.assign(Rig.AnchorJoints.size(), core::Vec3{0.0f, 0.0f, 0.0f});
    Sim.PreviousAnchorRotations.assign(Rig.AnchorJoints.size(), core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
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
        Sim.CurrentTails.size() != Rig.SimJoints.size() || Sim.PreviousTails.size() != Rig.SimJoints.size() ||
        Sim.PreviousJointHeads.size() != Rig.SimJoints.size() || Sim.PreviousRestTails.size() != Rig.SimJoints.size() ||
        Sim.ModelColliders.size() != Rig.Colliders.size() ||
        Sim.PreviousModelColliders.size() != Rig.Colliders.size() ||
        Sim.PreviousAnchorPositions.size() != Rig.AnchorJoints.size() ||
        Sim.PreviousAnchorRotations.size() != Rig.AnchorJoints.size()) {
        return;
    }

    // ---- Step scheduling: fixed tick split into substeps; throttled evaluations catch up -----------
    const f32 DeltaSec = (std::isfinite(Input.DeltaSec) && Input.DeltaSec > 0.0f) ? Input.DeltaSec : 0.0f;
    const f32 TickDeltaSec = (std::isfinite(Input.TickSec) && Input.TickSec > 0.0f) ? Input.TickSec : DeltaSec;
    u32 TickCount = 0;
    if (DeltaSec > 0.0f) {
        const f32 RawTicks = std::round(DeltaSec / TickDeltaSec);
        const f32 MaxTicks = static_cast<f32>(std::max(1u, Tuning.MaxCatchUpTicks));
        TickCount = static_cast<u32>(std::clamp(RawTicks, 1.0f, MaxTicks));
    }
    const u32 StepCount = TickCount * std::max(1u, Tuning.Substeps);
    const f32 SubstepDeltaSec = (StepCount > 0u) ? (DeltaSec / static_cast<f32>(StepCount)) : 0.0f;
    const f32 TickCountF = static_cast<f32>(TickCount);
    // Time the ticks simulated now cover (a hitch beyond MaxCatchUpTicks counts as MaxCatchUpTicks ticks).
    const f32 SimulatedSec = TickCountF * TickDeltaSec;

    const f32 RawScale = std::abs(Input.EntityUniformScale);
    const f32 EntityScale = (std::isfinite(RawScale) && RawScale > 1.0e-4f) ? RawScale : 1.0f;
    const f32 InverseScale = 1.0f / EntityScale;
    const core::Quat EntityRotation = Input.EntityWorldRotation;
    const core::Quat InverseEntityRotation = glm::conjugate(EntityRotation);

    // ---- Inertia clamp: keep tails in world space while the character moves, up to a limit ---------
    if (Sim.SimInitialized && StepCount > 0u) {
        const core::DVec3 RootDelta = Input.EntityWorldPosition.OffsetFrom(Sim.PreviousEntityWorldPosition);
        const f64 RootDistance = std::sqrt(glm::dot(RootDelta, RootDelta));
        if (!std::isfinite(RootDistance) ||
            RootDistance > static_cast<f64>(Tuning.TeleportResetSpeedMps) * static_cast<f64>(SimulatedSec)) {
            ResetSpringBoneSimulation(Sim);
        } else {
            core::Vec3 WorldShift{
                static_cast<f32>(-RootDelta.x),
                static_cast<f32>(-RootDelta.y),
                static_cast<f32>(-RootDelta.z),
            };
            const f32 RootDistanceF = static_cast<f32>(RootDistance);
            const f32 MaxDistance = Tuning.InertiaClampSpeedMps * SimulatedSec;
            if (RootDistanceF > MaxDistance) {
                WorldShift *= (RootDistanceF > 0.0f) ? (MaxDistance / RootDistanceF) : 0.0f;
            }
            const core::Vec3 ModelShift = (InverseEntityRotation * WorldShift) * InverseScale;

            core::Quat RelativeRotation{1.0f, 0.0f, 0.0f, 0.0f};
            const core::Quat& PreviousRotation = Sim.PreviousEntityWorldRotation;
            const bool RotationChanged = PreviousRotation.w != EntityRotation.w ||
                PreviousRotation.x != EntityRotation.x || PreviousRotation.y != EntityRotation.y ||
                PreviousRotation.z != EntityRotation.z;
            if (RotationChanged) {
                RelativeRotation = glm::normalize(InverseEntityRotation * PreviousRotation);
                if (RelativeRotation.w < 0.0f) {
                    RelativeRotation = -RelativeRotation;
                }
                const f32 Angle = 2.0f * std::acos(std::clamp(RelativeRotation.w, -1.0f, 1.0f));
                const f32 MaxAngle = glm::radians(Tuning.InertiaClampTurnRateDegPerSec) * SimulatedSec;
                if (Angle > MaxAngle) {
                    RelativeRotation = (Angle > 1.0e-6f)
                        ? glm::normalize(
                              glm::slerp(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, RelativeRotation, MaxAngle / Angle)
                          )
                        : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                }
                if (!std::isfinite(RelativeRotation.w) || !std::isfinite(RelativeRotation.x) ||
                    !std::isfinite(RelativeRotation.y) || !std::isfinite(RelativeRotation.z)) {
                    RelativeRotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                }
            }
            const bool HasShift = ModelShift.x != 0.0f || ModelShift.y != 0.0f || ModelShift.z != 0.0f;
            if (RotationChanged || HasShift) {
                // The last tick's animated pose moves with the tails: substeps then carry the joints along the
                // character's (clamped) world motion instead of jumping.
                for (usize Index = 0; Index < Sim.CurrentTails.size(); ++Index) {
                    Sim.CurrentTails[Index] = RelativeRotation * Sim.CurrentTails[Index] + ModelShift;
                    Sim.PreviousTails[Index] = RelativeRotation * Sim.PreviousTails[Index] + ModelShift;
                    Sim.PreviousJointHeads[Index] = RelativeRotation * Sim.PreviousJointHeads[Index] + ModelShift;
                    Sim.PreviousRestTails[Index] = RelativeRotation * Sim.PreviousRestTails[Index] + ModelShift;
                }
                for (SpringBoneModelCollider& Collider : Sim.PreviousModelColliders) {
                    Collider.PointA = RelativeRotation * Collider.PointA + ModelShift;
                    Collider.PointB = RelativeRotation * Collider.PointB + ModelShift;
                }
            }
        }
    }
    // A zero-dt evaluation (paused frame, offscreen capture) is read-only: it poses the joints from
    // the held tails but never commits simulation state, so extra evaluations cannot change later ticks.
    const bool CommitState = StepCount > 0u;
    if (CommitState) {
        Sim.PreviousEntityWorldPosition = Input.EntityWorldPosition;
        Sim.PreviousEntityWorldRotation = EntityRotation;
    }

    // ---- Colliders follow their bones (ones on solved joints again once their node is solved) -------
    const auto PoseCollider = [&](usize Index, const core::Mat4& BoneMatrix) {
        const SpringBoneRigCollider& Source = Rig.Colliders[Index];
        SpringBoneModelCollider& Destination = Sim.ModelColliders[Index];
        Destination.PointA = TransformPoint(BoneMatrix, Source.Offset);
        Destination.PointB = Source.IsCapsule ? TransformPoint(BoneMatrix, Source.Tail) : Destination.PointA;
        Destination.Radius = Source.Radius * glm::length(core::Vec3{BoneMatrix[0]});
        Destination.IsCapsule = Source.IsCapsule;
        if (!Sim.SimInitialized) {
            Sim.PreviousModelColliders[Index] = Destination;
        }
    };
    for (usize Index = 0; Index < Rig.Colliders.size(); ++Index) {
        PoseCollider(Index, ModelSpaceMatrices[Rig.Colliders[Index].JointIndex]);
    }
    // Called before a spring joint's solved matrix is stored: the matrices below it still hold the animated pose, so
    // the joint's solved-over-animated delta carries its driven colliders to where the solved bones will be.
    const auto PoseDrivenColliders =
        [&](const SpringBoneSimJoint& Joint, usize JIndex, const core::Mat4& SolvedMatrix) {
            if (Joint.DrivenColliderCount == 0u) {
                return;
            }
            const core::Mat4 Delta = SolvedMatrix * glm::inverse(ModelSpaceMatrices[JIndex]);
            for (u32 Ref = 0; Ref < Joint.DrivenColliderCount; ++Ref) {
                const u32 Index = Rig.DrivenColliders[Joint.DrivenColliderBegin + Ref];
                PoseCollider(Index, Delta * ModelSpaceMatrices[Rig.Colliders[Index].JointIndex]);
            }
        };

    const f32 RefHz = std::max(1.0f, Tuning.ReferenceRateHz);
    // Displacement gain so that one substep at the reference rate reproduces the VRM update exactly.
    const f32 ForceGain = SubstepDeltaSec * SubstepDeltaSec * RefHz * InverseScale;
    const f32 RetentionExponent = SubstepDeltaSec * RefHz;
    const f32 MaxInertia = std::max(0.0f, Tuning.MaxTailSpeedMps) * SubstepDeltaSec * InverseScale;
    const f32 StiffnessMultiplier = Tuning.StiffnessScale * Input.StiffnessScale;
    const f32 GravityMultiplier = Tuning.GravityScale * Input.GravityScale;
    const f32 DragMultiplier = Tuning.DragScale * Input.DragScale;
    const f32 WindMultiplier = Input.WindScale;
    const bool WindActive =
        WindMultiplier != 0.0f && (Tuning.Wind.Strength != 0.0f || Tuning.Wind.GustAmplitude != 0.0f);
    const core::DVec3 EntityPositionD = Input.EntityWorldPosition.ToDVec3();
    const bool WasInitialized = Sim.SimInitialized;
    u32 Penetrations = 0;
    u32 AngleClamps = 0;
    f32 MaxAngularSpeed = 0.0f;
    const f32 InverseSubstepDeltaSec = (SubstepDeltaSec > 0.0f) ? (1.0f / SubstepDeltaSec) : 0.0f;
    // Share of each anchor's animated motion that carries its chains along instead of becoming swing.
    const f32 AnchorCarry = 1.0f - std::clamp(Tuning.AnchorInertiaScale * Input.AnchorInertiaScale, 0.0f, 1.0f);
    const bool AnchorCarryActive = WasInitialized && StepCount > 0u && AnchorCarry > 0.0f;

    // ---- Single parent-before-child pass: simulate spring joints, re-run FK on their descendants ---
    for (const SpringBoneRigNode& Node : Rig.Nodes) {
        const usize JIndex = Node.JointIndex;
        const i32 Parent = Skeleton.Joints[JIndex].ParentIndex;
        const core::Mat4 LocalMatrix = LocalPoses[JIndex].ToMatrix();
        const core::Mat4 RestMatrix = (IsValidJointIndex(Parent, JointCount))
            ? (ModelSpaceMatrices[static_cast<usize>(Parent)] * LocalMatrix)
            : LocalMatrix;

        if (Node.SimJointIndex < 0) {
            ModelSpaceMatrices[JIndex] = RestMatrix;
            SkinningMatrices[JIndex] = RestMatrix * Skeleton.Joints[JIndex].InverseBindMatrix;
            continue;
        }

        const auto SimIndex = static_cast<usize>(Node.SimJointIndex);
        const SpringBoneSimJoint& Joint = Rig.SimJoints[SimIndex];
        const core::Vec3 JointPosition{RestMatrix[3]};
        // Tail in this joint's frame: walk the tail path from its deepest joint up through the animated locals.
        core::Vec3 TailLocal = Joint.VirtualTailLocal;
        for (u32 Step = Joint.TailPathCount; Step > 0u; --Step) {
            const JointLocalTransform& PathLocal = LocalPoses[Rig.TailPaths[Joint.TailPathBegin + Step - 1u]];
            const bool IsTailJoint = Step == Joint.TailPathCount && Joint.VirtualTailLocal == core::Vec3{0.0f};
            TailLocal = IsTailJoint ? PathLocal.Translation : TransformPoint(PathLocal.ToMatrix(), TailLocal);
        }
        const core::Vec3 RestTail = TransformPoint(RestMatrix, TailLocal);
        const core::Vec3 RestVector = RestTail - JointPosition;
        const f32 Length = glm::length(RestVector);
        if (!std::isfinite(Length) || Length <= MinBoneLength) {
            if (CommitState) {
                Sim.CurrentTails[SimIndex] = JointPosition;
                Sim.PreviousTails[SimIndex] = JointPosition;
                Sim.PreviousJointHeads[SimIndex] = JointPosition;
                Sim.PreviousRestTails[SimIndex] = RestTail;
            }
            PoseDrivenColliders(Joint, JIndex, RestMatrix);
            ModelSpaceMatrices[JIndex] = RestMatrix;
            SkinningMatrices[JIndex] = RestMatrix * Skeleton.Joints[JIndex].InverseBindMatrix;
            continue;
        }
        const core::Vec3 RestDirection = RestVector / Length;

        core::Vec3 Current = Sim.CurrentTails[SimIndex];
        core::Vec3 Previous = Sim.PreviousTails[SimIndex];
        if (!WasInitialized || !core::IsFiniteVec3(Current) || !core::IsFiniteVec3(Previous)) {
            Current = RestTail;
            Previous = RestTail;
        }
        core::Vec3 PreviousHead = Sim.PreviousJointHeads[SimIndex];
        core::Vec3 PreviousRestTail = Sim.PreviousRestTails[SimIndex];
        if (!WasInitialized || !core::IsFiniteVec3(PreviousHead) || !core::IsFiniteVec3(PreviousRestTail)) {
            PreviousHead = JointPosition;
            PreviousRestTail = RestTail;
        }

        if (StepCount > 0u) {
            core::Vec3 Force =
                InverseEntityRotation * (Joint.GravityDirection * (Joint.GravityPower * GravityMultiplier));
            if (WindActive) {
                const core::Vec3 WorldOffset = EntityRotation * (JointPosition * EntityScale);
                const core::DVec3 JointWorld{
                    EntityPositionD.x + static_cast<f64>(WorldOffset.x),
                    EntityPositionD.y + static_cast<f64>(WorldOffset.y),
                    EntityPositionD.z + static_cast<f64>(WorldOffset.z),
                };
                Force += InverseEntityRotation *
                    (EvaluateSpringBoneWind(Tuning.Wind, Input.SimTimeSec, JointWorld) * WindMultiplier);
            }
            const core::Vec3 ForceStep = Force * ForceGain;
            const f32 StiffnessStep = Joint.Stiffness * StiffnessMultiplier * ForceGain;
            const f32 InverseStepCount = 1.0f / static_cast<f32>(StepCount);
            const f32 Retention =
                std::pow(std::clamp(1.0f - Joint.DragForce * DragMultiplier, 0.0f, 1.0f), RetentionExponent);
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
                    const usize SideIndex = Rig.SideJoints[Joint.SideBegin + Side];
                    SideSwing += Sim.CurrentTails[SideIndex] - Sim.PreviousRestTails[SideIndex];
                }
                SideSwing /= static_cast<f32>(Joint.SideCount);
            }
            const f32 SideStep = (Linked && WasInitialized && core::IsFiniteVec3(SideSwing))
                ? 1.0f - std::pow(1.0f - std::clamp(Tuning.SideShare, 0.0f, 1.0f), RetentionExponent)
                : 0.0f;

            // The anchor's motion over this tick, interpolated like the joint heads below.
            bool CarryThisJoint = AnchorCarryActive && Joint.AnchorIndex >= 0;
            core::Vec3 AnchorPositionStart{0.0f};
            core::Vec3 AnchorPositionEnd{0.0f};
            core::Quat AnchorRotationStart{1.0f, 0.0f, 0.0f, 0.0f};
            core::Quat AnchorRotationEnd{1.0f, 0.0f, 0.0f, 0.0f};
            if (CarryThisJoint) {
                const auto AnchorIndex = static_cast<usize>(Joint.AnchorIndex);
                const core::Mat4& AnchorMatrix = ModelSpaceMatrices[Rig.AnchorJoints[AnchorIndex]];
                AnchorPositionStart = Sim.PreviousAnchorPositions[AnchorIndex];
                AnchorRotationStart = Sim.PreviousAnchorRotations[AnchorIndex];
                AnchorPositionEnd = core::Vec3{AnchorMatrix[3]};
                AnchorRotationEnd = core::ExtractRotation(AnchorMatrix);
                if (glm::dot(AnchorRotationStart, AnchorRotationEnd) < 0.0f) {
                    AnchorRotationEnd = -AnchorRotationEnd;
                }
                CarryThisJoint = core::IsFiniteVec3(AnchorPositionStart) && core::IsFiniteVec3(AnchorPositionEnd) &&
                    (AnchorPositionStart != AnchorPositionEnd || AnchorRotationStart != AnchorRotationEnd);
            }

            for (u32 Step = 0; Step < StepCount; ++Step) {
                // The animated joint and colliders move linearly from the last tick's pose to this one across
                // the substeps (the last substep lands exactly on this tick's pose).
                const bool LastStep = Step + 1u == StepCount;
                const f32 Alpha = LastStep ? 1.0f : static_cast<f32>(Step + 1u) * InverseStepCount;
                const core::Vec3 Head = LastStep ? JointPosition : glm::mix(PreviousHead, JointPosition, Alpha);
                core::Vec3 StepRestDirection = RestDirection;
                if (!LastStep) {
                    const core::Vec3 StepRestVector = glm::mix(PreviousRestTail, RestTail, Alpha) - Head;
                    const f32 StepRestLengthSquared = glm::dot(StepRestVector, StepRestVector);
                    if (std::isfinite(StepRestLengthSquared) && StepRestLengthSquared > MinBoneLength * MinBoneLength) {
                        StepRestDirection = StepRestVector / std::sqrt(StepRestLengthSquared);
                    }
                }
                if (CarryThisJoint) {
                    // Move both tails by AnchorCarry of the anchor's step motion: that much of the body motion
                    // carries the chain rigidly (velocity rotates along), only the rest is left behind as swing.
                    const f32 StartAlpha = static_cast<f32>(Step) * InverseStepCount;
                    const core::Vec3 PivotStart = glm::mix(AnchorPositionStart, AnchorPositionEnd, StartAlpha);
                    const core::Vec3 PivotEnd = glm::mix(AnchorPositionStart, AnchorPositionEnd, Alpha);
                    const core::Quat StepRotation = glm::normalize(
                        glm::slerp(AnchorRotationStart, AnchorRotationEnd, Alpha) *
                        glm::conjugate(glm::slerp(AnchorRotationStart, AnchorRotationEnd, StartAlpha))
                    );
                    const core::Quat CarryRotation =
                        glm::normalize(glm::slerp(core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, StepRotation, AnchorCarry));
                    const core::Vec3 CarryShift = (PivotEnd - PivotStart) * AnchorCarry;
                    Current = PivotStart + CarryRotation * (Current - PivotStart) + CarryShift;
                    Previous = PivotStart + CarryRotation * (Previous - PivotStart) + CarryShift;
                }
                core::Vec3 Next = Head + StepRestDirection * Length;
                if (Joint.Locked) {
                    // Head back to the animated pose no faster than the tail speed cap: a rod held off the body
                    // stays on the side it came from instead of being thrown through a collider it cannot clear.
                    const core::Vec3 Toward = Next - Current;
                    const f32 TowardLength = glm::length(Toward);
                    if (TowardLength > MaxInertia) {
                        Next = ConstrainLength(
                            Current + Toward * (MaxInertia / TowardLength),
                            Head,
                            Length,
                            StepRestDirection
                        );
                    }
                } else {
                    core::Vec3 Inertia = (Current - Previous) * Retention;
                    const f32 InertiaLength = glm::length(Inertia);
                    if (InertiaLength > MaxInertia) {
                        Inertia *= (InertiaLength > 0.0f) ? (MaxInertia / InertiaLength) : 0.0f;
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
                    for (u32 Iteration = 0; Iteration < Tuning.CollisionIterations; ++Iteration) {
                        for (u32 Ref = 0; Ref < Joint.ColliderRefCount; ++Ref) {
                            const u32 ColliderIndex = Rig.ColliderRefs[Joint.ColliderRefBegin + Ref];
                            const SpringBoneModelCollider& EndCollider = Sim.ModelColliders[ColliderIndex];
                            SpringBoneModelCollider StepCollider = EndCollider;
                            if (!LastStep) {
                                const SpringBoneModelCollider& StartCollider =
                                    Sim.PreviousModelColliders[ColliderIndex];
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
                const f32 AngularSpeed = std::acos(CosStep) * InverseSubstepDeltaSec;
                if (std::isfinite(AngularSpeed)) {
                    MaxAngularSpeed = std::max(MaxAngularSpeed, AngularSpeed);
                }
                Previous = Current;
                Current = Next;
            }
        } else {
            // Paused / zero-dt evaluation: hold the current swing on top of the refreshed pose. Tails that
            // already sit on the bone are used as is (re-normalizing is not bit-idempotent), so evaluating
            // an unchanged pose again reproduces the last tick's matrices exactly.
            const f32 HeldLength = glm::length(Current - JointPosition);
            if (!(std::abs(HeldLength - Length) <= Length * 1.0e-4f)) {
                Current = ConstrainLength(Current, JointPosition, Length, RestDirection);
            }
        }

        if (!core::IsFiniteVec3(Current)) {
            Current = RestTail;
            Previous = RestTail;
        }
        if (CommitState) {
            Sim.CurrentTails[SimIndex] = Current;
            Sim.PreviousTails[SimIndex] = Previous;
            Sim.PreviousJointHeads[SimIndex] = JointPosition;
            Sim.PreviousRestTails[SimIndex] = RestTail;
        }

        const core::Vec3 SwingDirection = (Current - JointPosition) / Length;
        const core::Quat Swing = RotationBetween(RestDirection, glm::normalize(SwingDirection));
        core::Mat4 NewMatrix = RestMatrix;
        NewMatrix[0] = core::Vec4{Swing * core::Vec3{RestMatrix[0]}, 0.0f};
        NewMatrix[1] = core::Vec4{Swing * core::Vec3{RestMatrix[1]}, 0.0f};
        NewMatrix[2] = core::Vec4{Swing * core::Vec3{RestMatrix[2]}, 0.0f};
        PoseDrivenColliders(Joint, JIndex, NewMatrix);
        ModelSpaceMatrices[JIndex] = NewMatrix;
        SkinningMatrices[JIndex] = NewMatrix * Skeleton.Joints[JIndex].InverseBindMatrix;
    }

    if (CommitState) {
        std::ranges::copy(Sim.ModelColliders, Sim.PreviousModelColliders.begin());
        for (usize AnchorIndex = 0; AnchorIndex < Rig.AnchorJoints.size(); ++AnchorIndex) {
            const core::Mat4& AnchorMatrix = ModelSpaceMatrices[Rig.AnchorJoints[AnchorIndex]];
            Sim.PreviousAnchorPositions[AnchorIndex] = core::Vec3{AnchorMatrix[3]};
            Sim.PreviousAnchorRotations[AnchorIndex] = core::ExtractRotation(AnchorMatrix);
        }
        Sim.SimInitialized = true;
        Sim.LastPenetrations = Penetrations;
        Sim.LastAngleClamps = AngleClamps;
        Sim.LastMaxAngularSpeedRadPerSec = MaxAngularSpeed;
    }
    Sim.LastSubsteps = StepCount;
}

}  // namespace plana::anim
