#include "plana/cooker/BodyShapes.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>
#include <ranges>
#include <span>
#include <utility>
#include <vector>

namespace plana::cooker {

namespace {

using asset::HumanoidBoneId;

constexpr usize MinPoints = 12;

struct OwnedPoint {
    core::Vec3 PositionM{0.0f, 0.0f, 0.0f};
    HumanoidBoneId Bone = HumanoidBoneId::Invalid;
    // Moved by a joint below the bone that is no humanoid bone itself: a skirt, a coat tail, a twist joint.
    bool Hangs = false;
};

[[nodiscard]] std::optional<f32> Percentile(std::vector<f32> Values, f32 Share) {
    if (Values.size() < MinPoints) {
        return std::nullopt;
    }
    const auto Nth = Values.begin() + static_cast<std::ptrdiff_t>(static_cast<f32>(Values.size() - 1) * Share);
    std::ranges::nth_element(Values, Nth);
    return *Nth;
}

[[nodiscard]] bool IsTrunk(HumanoidBoneId Bone) noexcept {
    return Bone == HumanoidBoneId::Hips || Bone == HumanoidBoneId::Spine || Bone == HumanoidBoneId::Chest ||
        Bone == HumanoidBoneId::UpperChest;
}

[[nodiscard]] bool IsHandPart(HumanoidBoneId Bone, bool Left) noexcept {
    const HumanoidBoneId Hand = Left ? HumanoidBoneId::LeftHand : HumanoidBoneId::RightHand;
    const HumanoidBoneId First = Left ? HumanoidBoneId::LeftThumbMetacarpal : HumanoidBoneId::RightThumbMetacarpal;
    const HumanoidBoneId Last = Left ? HumanoidBoneId::LeftLittleDistal : HumanoidBoneId::RightLittleDistal;
    return Bone == Hand || (Bone >= First && Bone <= Last);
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
        OwnedPoints.reserve(Points.size());
        for (const BodyPoint& Point : Points) {
            if (Point.Joint >= Skeleton.Joints.size()) {
                continue;
            }
            const core::Mat4 ToModel = BindModel[Point.Joint] * Skeleton.Joints[Point.Joint].InverseBindMatrix;
            HumanoidBoneId Bone = Avatar.FindBoneByJointIndex(Point.Joint);
            const bool Hangs = Bone == HumanoidBoneId::Invalid;
            for (i32 Joint = Skeleton.Joints[Point.Joint].ParentIndex; Bone == HumanoidBoneId::Invalid && Joint >= 0;
                 Joint = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex) {
                Bone = Avatar.FindBoneByJointIndex(static_cast<u32>(Joint));
            }
            if (Bone != HumanoidBoneId::Invalid) {
                OwnedPoints.push_back({
                    .PositionM = core::Vec3{ToModel * core::Vec4{Point.PositionM, 1.0f}},
                    .Bone = Bone,
                    .Hangs = Hangs,
                });
            }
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

    template <typename Belongs, typename Measure>
    [[nodiscard]] std::vector<f32> Collect(const Belongs& IsPart, const Measure& ValueOf) const {
        std::vector<f32> Values;
        for (const OwnedPoint& Point : OwnedPoints) {
            if (IsPart(Point)) {
                Values.push_back(ValueOf(Point.PositionM));
            }
        }
        return Values;
    }

    void Add(HumanoidBoneId Bone, const core::Vec3& StartM, const core::Vec3& EndM, f32 RadiusM) {
        const core::Mat4 ToJoint = glm::inverse(BindModel[static_cast<usize>(Avatar.FindJointIndex(Bone))]);
        Shapes.push_back({
            .Bone = Bone,
            .StartM = core::Vec3{ToJoint * core::Vec4{StartM, 1.0f}},
            .EndM = core::Vec3{ToJoint * core::Vec4{EndM, 1.0f}},
            .RadiusM = RadiusM,
        });
    }

    // The trunk is wider than deep, so its capsules lie from side to side.
    void MeasureTrunk(HumanoidBoneId Bone) {
        const auto IsPart = [Bone](const OwnedPoint& Point) {
            return Point.Bone == Bone && !Point.Hangs;
        };
        const std::vector<f32> Depths = Collect(IsPart, [](const core::Vec3& PositionM) {
            return PositionM.z;
        });
        const std::optional<f32> Front = Percentile(Depths, 0.1f);
        const std::optional<f32> Back = Percentile(Depths, 0.9f);
        const std::optional<f32> HalfWidth = Percentile(
            Collect(
                IsPart,
                [](const core::Vec3& PositionM) {
                    return std::abs(PositionM.x);
                }
            ),
            0.9f
        );
        const std::optional<f32> Height = Percentile(
            Collect(
                IsPart,
                [](const core::Vec3& PositionM) {
                    return PositionM.y;
                }
            ),
            0.5f
        );
        if (!Front || !Back || !HalfWidth || !Height) {
            return;
        }
        const f32 RadiusM = std::min((*Back - *Front) * 0.5f, *HalfWidth);
        const core::Vec3 CenterM{0.0f, *Height, (*Front + *Back) * 0.5f};
        const core::Vec3 SideM{*HalfWidth - RadiusM, 0.0f, 0.0f};
        Add(Bone, CenterM - SideM, CenterM + SideM, RadiusM);
    }

    void MeasureThigh(bool Left) {
        const HumanoidBoneId Bone = Left ? HumanoidBoneId::LeftUpperLeg : HumanoidBoneId::RightUpperLeg;
        const std::optional<core::Vec3> Hip = JointM(Bone);
        const std::optional<core::Vec3> Knee =
            JointM(Left ? HumanoidBoneId::LeftLowerLeg : HumanoidBoneId::RightLowerLeg);
        if (!Hip || !Knee || !Avatar.Bones[static_cast<usize>(HumanoidBoneId::Hips)].IsMapped()) {
            return;
        }
        const auto DistanceToThigh = [&](const core::Vec3& PositionM) {
            const core::Vec3 Along = glm::normalize(*Knee - *Hip);
            const core::Vec3 FromHip = PositionM - *Hip;
            return glm::length(FromHip - Along * glm::dot(FromHip, Along));
        };
        const auto IsOnThisSide = [&](const core::Vec3& PositionM) {
            return (PositionM.x > 0.0f) == (Hip->x > 0.0f);
        };
        const std::optional<f32> ThighM = Percentile(
            Collect(
                [&](const OwnedPoint& Point) {
                    return Point.Bone == Bone && !Point.Hangs && IsOnThisSide(Point.PositionM);
                },
                DistanceToThigh
            ),
            0.85f
        );
        if (!ThighM) {
            return;
        }
        Add(Bone, *Hip, *Knee, *ThighM);
        // Only what hangs beside the leg: a tail or a bow behind the back is not in the way of a hand.
        const std::optional<f32> SkirtM = Percentile(
            Collect(
                [&](const OwnedPoint& Point) {
                    return Point.Hangs && (IsTrunk(Point.Bone) || Point.Bone == Bone) &&
                        IsOnThisSide(Point.PositionM) && Point.PositionM.y < Hip->y && Point.PositionM.y > Knee->y &&
                        std::abs(Point.PositionM.z - Hip->z) < *ThighM;
                },
                DistanceToThigh
            ),
            0.85f
        );
        if (SkirtM && *SkirtM > *ThighM) {
            Add(HumanoidBoneId::Hips, *Hip, *Knee, *SkirtM);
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
        const core::Vec3 Along = glm::normalize(*Wrist - *Elbow);
        const auto AlongFromWrist = [&](const core::Vec3& PositionM) {
            return glm::dot(PositionM - *Wrist, Along);
        };
        const auto DistanceToArm = [&](const core::Vec3& PositionM) {
            return glm::length(PositionM - *Wrist - Along * AlongFromWrist(PositionM));
        };
        const std::optional<f32> ForearmM = Percentile(
            Collect(
                [&](const OwnedPoint& Point) {
                    return Point.Bone == LowerArm;
                },
                DistanceToArm
            ),
            0.75f
        );
        if (ForearmM) {
            Add(LowerArm, *Elbow, *Wrist, *ForearmM);
        }
        const auto IsHand = [&](const OwnedPoint& Point) {
            return IsHandPart(Point.Bone, Left);
        };
        const std::optional<f32> LengthM = Percentile(Collect(IsHand, AlongFromWrist), 0.9f);
        const std::optional<f32> HandM = Percentile(Collect(IsHand, DistanceToArm), 0.5f);
        if (LengthM && HandM) {
            Add(Hand, *Wrist, *Wrist + Along * std::max(0.0f, *LengthM), *HandM);
        }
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
    std::vector<BodyPoint>& OutPoints
) {
    for (const auto& [Vertex, Skin] : std::views::zip(Vertices, SkinVertices)) {
        const auto Heaviest = std::ranges::max_element(Skin.WeightsUnorm16) - Skin.WeightsUnorm16.begin();
        OutPoints.push_back({
            .PositionM = core::Vec3{Vertex.Position[0], Vertex.Position[1], Vertex.Position[2]},
            .Joint = Skin.JointIndices[static_cast<usize>(Heaviest)],
        });
    }
}

std::vector<asset::BodyShapeDescription> MeasureBodyShapes(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar,
    std::span<const BodyPoint> Points
) {
    return BodyMeasure(Skeleton, Avatar, Points).Run();
}

}  // namespace plana::cooker
