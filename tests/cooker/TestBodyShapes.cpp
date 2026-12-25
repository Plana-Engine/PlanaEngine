#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <numbers>
#include <vector>

#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Math.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/BodyShapes.h"

namespace {

using namespace plana;
using asset::HumanoidBoneId;

struct Body {
    asset::SkeletonAssetData Skeleton;
    asset::HumanoidAvatarData Avatar;
    std::vector<cooker::BodyPoint> Points;

    u32 AddJoint(const char* Name, i32 Parent, const core::Vec3& ModelM) {
        const core::Vec3 ParentM =
            Parent >= 0 ? -core::Vec3{Skeleton.Joints[static_cast<usize>(Parent)].InverseBindMatrix[3]} : core::Vec3{};
        Skeleton.Joints.push_back({
            .Name = Name,
            .ParentIndex = Parent,
            .BindTranslation = ModelM - ParentM,
            .InverseBindMatrix = glm::translate(core::Mat4{1.0f}, -ModelM),
        });
        return static_cast<u32>(Skeleton.Joints.size() - 1u);
    }

    u32 AddBone(HumanoidBoneId Bone, i32 Parent, const core::Vec3& ModelM) {
        const u32 Joint = AddJoint(asset::HumanoidBoneIdToVrmName(Bone), Parent, ModelM);
        Avatar.Bones[static_cast<usize>(Bone)].JointIndex = static_cast<i32>(Joint);
        return Joint;
    }

    // Rings of points around an upright line.
    void AddTube(u32 Joint, const core::Vec3& TopM, f32 LengthM, f32 RadiusM) {
        for (i32 Row = 0; Row <= 10; ++Row) {
            for (i32 Step = 0; Step < 24; ++Step) {
                const f32 Angle = static_cast<f32>(Step) * std::numbers::pi_v<f32> / 12.0f;
                const f32 Down = LengthM * static_cast<f32>(Row) / 10.0f;
                Points.push_back({
                    .PositionM = TopM + core::Vec3{std::cos(Angle) * RadiusM, -Down, std::sin(Angle) * RadiusM},
                    .Joint = Joint,
                });
            }
        }
    }
};

}  // namespace

TEST_CASE("The cooker measures the thigh and the skirt around it from the mesh", "[cooker]") {
    Body Made;
    const u32 Hips = Made.AddBone(HumanoidBoneId::Hips, -1, {0.0f, 1.0f, 0.0f});
    const u32 Thigh = Made.AddBone(HumanoidBoneId::RightUpperLeg, static_cast<i32>(Hips), {0.1f, 0.9f, 0.0f});
    Made.AddBone(HumanoidBoneId::RightLowerLeg, static_cast<i32>(Thigh), {0.1f, 0.5f, 0.0f});
    Made.AddTube(Thigh, {0.1f, 0.9f, 0.0f}, 0.4f, 0.07f);

    const std::vector<asset::BodyShapeDescription> Bare =
        cooker::MeasureBodyShapes(Made.Skeleton, Made.Avatar, Made.Points);
    REQUIRE(Bare.size() == 1u);
    CHECK(Bare[0].Bone == HumanoidBoneId::RightUpperLeg);
    CHECK(Bare[0].RadiusM == Catch::Approx(0.07f).margin(1e-4));
    CHECK(Bare[0].StartM.y == Catch::Approx(0.0f).margin(1e-4));
    CHECK(Bare[0].EndM.y == Catch::Approx(-0.4f).margin(1e-4));

    const u32 Skirt = Made.AddJoint("Skirt", static_cast<i32>(Hips), {0.0f, 1.0f, 0.0f});
    Made.AddTube(Skirt, {0.0f, 0.88f, 0.0f}, 0.3f, 0.25f);
    const std::vector<asset::BodyShapeDescription> Dressed =
        cooker::MeasureBodyShapes(Made.Skeleton, Made.Avatar, Made.Points);
    REQUIRE(Dressed.size() == 2u);
    CHECK(Dressed[1].Bone == HumanoidBoneId::Hips);
    CHECK(Dressed[1].RadiusM == Catch::Approx(0.15f).margin(0.01));

    Made.Avatar.BodyShapes = Dressed;
    const core::Result<asset::HumanoidAvatarData> Read =
        asset::HumanoidAvatarFromJsonText(asset::HumanoidAvatarToJsonText(Made.Avatar));
    REQUIRE(Read);
    REQUIRE(Read->BodyShapes.size() == 2u);
    CHECK(Read->BodyShapes[1].Bone == HumanoidBoneId::Hips);
    CHECK(Read->BodyShapes[1].RadiusM == Catch::Approx(Dressed[1].RadiusM));
}
#endif
