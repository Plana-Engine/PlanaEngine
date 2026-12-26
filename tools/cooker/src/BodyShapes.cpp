#include "plana/cooker/BodyShapes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <ranges>
#include <span>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "CapsuleFit.h"

namespace plana::cooker {

namespace {

using asset::HumanoidBoneId;

constexpr usize MinPoints = 12;

struct OwnedPoint {
    SurfacePoint Surface;
    HumanoidBoneId Bone = HumanoidBoneId::Invalid;
    // Swings on spring bones below the bone: a skirt, a coat tail.
    bool Hangs = false;
};

[[nodiscard]] f32 Percentile(std::vector<f32> Values, f32 Share) {
    const auto Nth = Values.begin() + static_cast<std::ptrdiff_t>(static_cast<f32>(Values.size() - 1) * Share);
    std::ranges::nth_element(Values, Nth);
    return *Nth;
}

[[nodiscard]] bool IsTrunk(HumanoidBoneId Bone) noexcept {
    return Bone == HumanoidBoneId::Hips || Bone == HumanoidBoneId::Spine || Bone == HumanoidBoneId::Chest ||
        Bone == HumanoidBoneId::UpperChest;
}

[[nodiscard]] bool IsUpperLeg(HumanoidBoneId Bone) noexcept {
    return Bone == HumanoidBoneId::LeftUpperLeg || Bone == HumanoidBoneId::RightUpperLeg;
}

[[nodiscard]] bool IsHandPart(HumanoidBoneId Bone, bool Left) noexcept {
    const HumanoidBoneId Hand = Left ? HumanoidBoneId::LeftHand : HumanoidBoneId::RightHand;
    const HumanoidBoneId First = Left ? HumanoidBoneId::LeftThumbMetacarpal : HumanoidBoneId::RightThumbMetacarpal;
    const HumanoidBoneId Last = Left ? HumanoidBoneId::LeftLittleDistal : HumanoidBoneId::RightLittleDistal;
    return Bone == Hand || (Bone >= First && Bone <= Last);
}

[[nodiscard]] std::vector<bool> FindSwingingJoints(
    const asset::SkeletonAssetData& Skeleton,
    const asset::SpringBoneSetDescription& SpringBones
) {
    std::unordered_set<std::string_view> Names;
    for (const asset::SpringBoneSpringDescription& Spring : SpringBones.Springs) {
        for (const asset::SpringBoneJointDescription& Joint : Spring.Joints) {
            Names.insert(Joint.JointName);
        }
    }
    std::vector<bool> Swings(Skeleton.Joints.size());
    for (usize Index = 0; Index < Skeleton.Joints.size(); ++Index) {
        const i32 Parent = Skeleton.Joints[Index].ParentIndex;
        Swings[Index] =
            Names.contains(Skeleton.Joints[Index].Name) || (Parent >= 0 && Swings[static_cast<usize>(Parent)]);
    }
    return Swings;
}

class BodyMeasure {
public:
    BodyMeasure(
        const asset::SkeletonAssetData& Skeleton,
        const asset::HumanoidAvatarData& InAvatar,
        std::span<const BodyPoint> Points
    )
        : Avatar(InAvatar) {
        asset::ComputeSkeletonBindModelMatrices(Skeleton, BindModel);
        const std::vector<bool> Swings = FindSwingingJoints(Skeleton, Avatar.SpringBones);
        OwnedPoints.reserve(Points.size());
        for (const BodyPoint& Point : Points) {
            if (Point.Joint >= Skeleton.Joints.size()) {
                continue;
            }
            const core::Mat4 ToModel = BindModel[Point.Joint] * Skeleton.Joints[Point.Joint].InverseBindMatrix;
            HumanoidBoneId Bone = Avatar.FindBoneByJointIndex(Point.Joint);
            const bool IsHelper = Bone == HumanoidBoneId::Invalid;
            for (i32 Joint = Skeleton.Joints[Point.Joint].ParentIndex; Bone == HumanoidBoneId::Invalid && Joint >= 0;
                 Joint = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex) {
                Bone = Avatar.FindBoneByJointIndex(static_cast<u32>(Joint));
            }
            if (Bone == HumanoidBoneId::Invalid) {
                continue;
            }
            const core::Vec3 PositionM{ToModel * core::Vec4{Point.PositionM, 1.0f}};
            const bool Hangs = Swings[Point.Joint];
            OwnedPoints.push_back({
                .Surface = {.PositionM = PositionM, .AreaM2 = Point.AreaM2},
                .Bone = IsHelper && !Hangs && Bone == HumanoidBoneId::Hips ? FindLegPart(PositionM) : Bone,
                .Hangs = Hangs,
            });
        }
    }

    [[nodiscard]] std::vector<asset::BodyShapeDescription> Run() {
        for (const HumanoidBoneId Bone :
             {HumanoidBoneId::Hips, HumanoidBoneId::Spine, HumanoidBoneId::Chest, HumanoidBoneId::UpperChest}) {
            MeasureTrunk(Bone);
        }
        for (const bool Left : {true, false}) {
            MeasureThigh(Left);
            MeasureArm(Left);
        }
        return std::move(Shapes);
    }

private:
    [[nodiscard]] std::optional<core::Vec3> JointM(HumanoidBoneId Bone) const {
        const i32 Joint = Avatar.FindJointIndex(Bone);
        return Joint >= 0 ? std::optional(core::Vec3{BindModel[static_cast<usize>(Joint)][3]}) : std::nullopt;
    }

    // MMD models skin the legs to helper joints that hang from the hips and copy the leg bones.
    [[nodiscard]] HumanoidBoneId FindLegPart(const core::Vec3& PositionM) const {
        for (const bool Left : {true, false}) {
            const HumanoidBoneId Upper = Left ? HumanoidBoneId::LeftUpperLeg : HumanoidBoneId::RightUpperLeg;
            const HumanoidBoneId Lower = Left ? HumanoidBoneId::LeftLowerLeg : HumanoidBoneId::RightLowerLeg;
            const std::optional<core::Vec3> Hip = JointM(Upper);
            const std::optional<core::Vec3> Knee = JointM(Lower);
            if (Hip && Knee && (PositionM.x > 0.0f) == (Hip->x > 0.0f) && PositionM.y < Hip->y) {
                return PositionM.y > Knee->y ? Upper : Lower;
            }
        }
        return HumanoidBoneId::Hips;
    }

    // Empty when a part has too few points to measure.
    template <typename Belongs>
    [[nodiscard]] std::vector<SurfacePoint> Collect(const Belongs& IsPart) const {
        std::vector<SurfacePoint> Surface;
        for (const OwnedPoint& Point : OwnedPoints) {
            if (IsPart(Point)) {
                Surface.push_back(Point.Surface);
            }
        }
        return Surface.size() >= MinPoints ? Surface : std::vector<SurfacePoint>{};
    }

    template <typename Measure>
    [[nodiscard]] static f32 ValueAt(std::span<const SurfacePoint> Surface, const Measure& ValueOf, f32 Share = 0.5f) {
        std::vector<f32> Values;
        for (const SurfacePoint& Point : Surface) {
            Values.push_back(ValueOf(Point.PositionM));
        }
        return Percentile(std::move(Values), Share);
    }

    void Add(HumanoidBoneId Bone, const FittedCapsule& Capsule) {
        const core::Mat4 ToJoint = glm::inverse(BindModel[static_cast<usize>(Avatar.FindJointIndex(Bone))]);
        Shapes.push_back({
            .Bone = Bone,
            .StartM = core::Vec3{ToJoint * core::Vec4{Capsule.StartM, 1.0f}},
            .EndM = core::Vec3{ToJoint * core::Vec4{Capsule.EndM, 1.0f}},
            .StartRadiusM = std::max(Capsule.StartRadiusM, 0.0f),
            .EndRadiusM = std::max(Capsule.EndRadiusM, 0.0f),
        });
    }

    // The trunk is wider than deep, so its capsules lie from side to side.
    void MeasureTrunk(HumanoidBoneId Bone) {
        const std::optional<core::Vec3> Joint = JointM(Bone);
        const std::optional<core::Vec3> Shoulder = JointM(HumanoidBoneId::LeftUpperArm);
        if (!Joint || !Shoulder) {
            return;
        }
        // Wings or a pack on the back reach farther from the spine than the body.
        const f32 BodyReachM = std::abs(Shoulder->x) * 2.0f;
        const std::vector<SurfacePoint> Surface = Collect([&](const OwnedPoint& Point) {
            return Point.Bone == Bone && !Point.Hangs && glm::distance(Point.Surface.PositionM, *Joint) < BodyReachM;
        });
        if (Surface.empty()) {
            return;
        }
        const f32 HeightM = ValueAt(Surface, [](const core::Vec3& PositionM) {
            return PositionM.y;
        });
        const f32 DepthM = ValueAt(Surface, [](const core::Vec3& PositionM) {
            return PositionM.z;
        });
        // Starts small, inside whatever stands off the body.
        const f32 RadiusM = ValueAt(
            Surface,
            [&](const core::Vec3& PositionM) {
                return glm::length(PositionM - core::Vec3{0.0f, HeightM, DepthM});
            },
            0.25f
        );
        Add(Bone, FitCapsule(Surface, {RadiusM * 0.5f, HeightM, DepthM, RadiusM}, 4, [](const CapsuleNumbers& Numbers) {
                return FittedCapsule{
                    .StartM = {-std::abs(Numbers[0]), Numbers[1], Numbers[2]},
                    .EndM = {std::abs(Numbers[0]), Numbers[1], Numbers[2]},
                    .StartRadiusM = Numbers[3],
                    .EndRadiusM = Numbers[3],
                };
            }));
    }

    // A capsule from joint to joint that may leave the line between them sideways.
    [[nodiscard]] static FittedCapsule FitLimb(
        std::span<const SurfacePoint> Surface,
        const core::Vec3& StartM,
        const core::Vec3& EndM
    ) {
        const core::Vec3 Along = glm::normalize(EndM - StartM);
        const core::Vec3 Across =
            glm::normalize(glm::cross(Along, std::abs(Along.z) < 0.9f ? core::Vec3{0, 0, 1} : core::Vec3{0, 1, 0}));
        const core::Vec3 Other = glm::cross(Along, Across);
        const f32 RadiusM = MedianDistanceM(Surface, StartM, Along);
        return FitCapsule(Surface, {RadiusM, RadiusM}, 6, [&](const CapsuleNumbers& Numbers) {
            return FittedCapsule{
                .StartM = StartM + Across * Numbers[2] + Other * Numbers[3],
                .EndM = EndM + Across * Numbers[4] + Other * Numbers[5],
                .StartRadiusM = Numbers[0],
                .EndRadiusM = Numbers[1],
            };
        });
    }

    [[nodiscard]] static f32 MedianDistanceM(
        std::span<const SurfacePoint> Surface,
        const core::Vec3& StartM,
        const core::Vec3& Along
    ) {
        return ValueAt(Surface, [&](const core::Vec3& PositionM) {
            const core::Vec3 FromStart = PositionM - StartM;
            return glm::length(FromStart - Along * glm::dot(FromStart, Along));
        });
    }

    void MeasureThigh(bool Left) {
        const HumanoidBoneId Bone = Left ? HumanoidBoneId::LeftUpperLeg : HumanoidBoneId::RightUpperLeg;
        const std::optional<core::Vec3> Hip = JointM(Bone);
        const std::optional<core::Vec3> Knee =
            JointM(Left ? HumanoidBoneId::LeftLowerLeg : HumanoidBoneId::RightLowerLeg);
        if (!Hip || !Knee || !Avatar.Bones[static_cast<usize>(HumanoidBoneId::Hips)].IsMapped()) {
            return;
        }
        const std::vector<SurfacePoint> ThighSurface = Collect([&](const OwnedPoint& Point) {
            return Point.Bone == Bone && !Point.Hangs && (Point.Surface.PositionM.x > 0.0f) == (Hip->x > 0.0f);
        });
        if (ThighSurface.empty()) {
            return;
        }
        const FittedCapsule Thigh = FitLimb(ThighSurface, *Hip, *Knee);
        Add(Bone, Thigh);

        // Only what hangs beside the leg: a tail or a bow behind the back is not in the way of a hand. A skirt has few
        // points, so both sides are measured together.
        std::vector<SurfacePoint> Skirt = Collect([&](const OwnedPoint& Point) {
            const core::Vec3& PositionM = Point.Surface.PositionM;
            return Point.Hangs && (IsTrunk(Point.Bone) || IsUpperLeg(Point.Bone)) && PositionM.y < Hip->y &&
                PositionM.y > Knee->y &&
                std::abs(PositionM.z - Hip->z) < (Thigh.StartRadiusM + Thigh.EndRadiusM) * 0.5f;
        });
        if (Skirt.empty()) {
            return;
        }
        for (SurfacePoint& Point : Skirt) {
            Point.PositionM.x = std::copysign(Point.PositionM.x, Hip->x);
        }
        const core::Vec3 Along = glm::normalize(*Knee - *Hip);
        const f32 HemM = ValueAt(
            Skirt,
            [&](const core::Vec3& PositionM) {
                return glm::dot(PositionM - *Hip, Along);
            },
            0.95f
        );
        const f32 RadiusM = MedianDistanceM(Skirt, *Hip, Along);
        const FittedCapsule Cone = FitCapsule(Skirt, {RadiusM, RadiusM}, 2, [&](const CapsuleNumbers& Numbers) {
            return FittedCapsule{
                .StartM = *Hip,
                .EndM = *Hip + Along * HemM,
                .StartRadiusM = Numbers[0],
                .EndRadiusM = Numbers[1],
            };
        });
        if (Cone.EndRadiusM > Thigh.StartRadiusM) {
            Add(HumanoidBoneId::Hips, Cone);
            Shapes.back().FlatEnds = true;
        }
    }

    void MeasureArm(bool Left) {
        const HumanoidBoneId LowerArm = Left ? HumanoidBoneId::LeftLowerArm : HumanoidBoneId::RightLowerArm;
        const HumanoidBoneId Hand = Left ? HumanoidBoneId::LeftHand : HumanoidBoneId::RightHand;
        const std::optional<core::Vec3> Elbow = JointM(LowerArm);
        const std::optional<core::Vec3> Wrist = JointM(Hand);
        if (!Elbow || !Wrist || glm::distance(*Elbow, *Wrist) < 1e-4f) {
            return;
        }
        const std::vector<SurfacePoint> Forearm = Collect([&](const OwnedPoint& Point) {
            return Point.Bone == LowerArm;
        });
        if (!Forearm.empty()) {
            Add(LowerArm, FitLimb(Forearm, *Elbow, *Wrist));
        }
        const std::vector<SurfacePoint> HandSurface = Collect([&](const OwnedPoint& Point) {
            return IsHandPart(Point.Bone, Left);
        });
        if (HandSurface.empty()) {
            return;
        }
        const core::Vec3 Along = glm::normalize(*Wrist - *Elbow);
        const f32 LengthM = ValueAt(HandSurface, [&](const core::Vec3& PositionM) {
            return glm::dot(PositionM - *Wrist, Along);
        });
        const f32 RadiusM = MedianDistanceM(HandSurface, *Wrist, Along);
        Add(Hand, FitCapsule(HandSurface, {LengthM, RadiusM}, 2, [&](const CapsuleNumbers& Numbers) {
                return FittedCapsule{
                    .StartM = *Wrist,
                    .EndM = *Wrist + Along * std::max(Numbers[0], 0.0f),
                    .StartRadiusM = Numbers[1],
                    .EndRadiusM = Numbers[1],
                };
            }));
    }

    const asset::HumanoidAvatarData& Avatar;
    std::vector<core::Mat4> BindModel;
    std::vector<OwnedPoint> OwnedPoints;
    std::vector<asset::BodyShapeDescription> Shapes;
};

}  // namespace

void AppendBodyPoints(
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const asset::SkinnedVertexBinary> SkinVertices,
    std::span<const u32> Indices,
    std::span<const f32> DrawnShares,
    std::vector<BodyPoint>& OutPoints
) {
    const usize First = OutPoints.size();
    for (const auto& [Vertex, Skin] : std::views::zip(Vertices, SkinVertices)) {
        const auto Heaviest =
            static_cast<usize>(std::ranges::max_element(Skin.WeightsUnorm16) - Skin.WeightsUnorm16.begin());
        OutPoints.push_back({
            .PositionM = core::Vec3{Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]},
            .Joint = Skin.JointIndices[Heaviest],
        });
    }
    const std::span<BodyPoint> Added = std::span{OutPoints}.subspan(First);
    for (const auto& [Corners, DrawnShare] : std::views::zip(Indices | std::views::chunk(3), DrawnShares)) {
        const core::Vec3& CornerM = Added[Corners[0]].PositionM;
        const f32 AreaM2 = DrawnShare * 0.5f *
            glm::length(glm::cross(Added[Corners[1]].PositionM - CornerM, Added[Corners[2]].PositionM - CornerM));
        for (const u32 Corner : Corners) {
            Added[Corner].AreaM2 += AreaM2 / 3.0f;
        }
    }
    const auto Undrawn = std::ranges::remove(Added, 0.0f, &BodyPoint::AreaM2);
    OutPoints.resize(OutPoints.size() - Undrawn.size());
}

std::vector<asset::BodyShapeDescription> MeasureBodyShapes(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar,
    std::span<const BodyPoint> Points
) {
    return BodyMeasure(Skeleton, Avatar, Points).Run();
}

}  // namespace plana::cooker
