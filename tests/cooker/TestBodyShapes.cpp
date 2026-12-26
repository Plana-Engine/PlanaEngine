#include <algorithm>
#include <array>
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
    void AddTube(u32 Joint, const core::Vec3& TopM, f32 LengthM, f32 TopRadiusM, f32 BottomRadiusM) {
        for (i32 Row = 0; Row <= 10; ++Row) {
            const f32 Share = static_cast<f32>(Row) / 10.0f;
            const f32 Down = LengthM * Share;
            const f32 RadiusM = std::lerp(TopRadiusM, BottomRadiusM, Share);
            for (i32 Step = 0; Step < 24; ++Step) {
                const f32 Angle = static_cast<f32>(Step) * std::numbers::pi_v<f32> / 12.0f;
                Points.push_back({
                    .PositionM = TopM + core::Vec3{std::cos(Angle) * RadiusM, -Down, std::sin(Angle) * RadiusM},
                    .Joint = Joint,
                    .AreaM2 = 1e-3f,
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
    Made.AddTube(Thigh, {0.1f, 0.9f, 0.0f}, 0.4f, 0.07f, 0.07f);

    const std::vector<asset::BodyShapeDescription> Bare =
        cooker::MeasureBodyShapes(Made.Skeleton, Made.Avatar, Made.Points);
    REQUIRE(Bare.size() == 1u);
    CHECK(Bare[0].Bone == HumanoidBoneId::RightUpperLeg);
    CHECK(Bare[0].StartRadiusM == Catch::Approx(0.07f).margin(1e-4));
    CHECK(Bare[0].StartM.y == Catch::Approx(0.0f).margin(1e-4));
    CHECK(Bare[0].EndM.y == Catch::Approx(-0.4f).margin(1e-4));

    const u32 Skirt = Made.AddJoint("Skirt", static_cast<i32>(Hips), {0.0f, 1.0f, 0.0f});
    Made.AddTube(Skirt, {0.0f, 0.88f, 0.0f}, 0.3f, 0.2f, 0.3f);
    Made.Avatar.SpringBones.Springs.push_back({.Name = "Skirt", .Joints = {{.JointName = "Skirt"}}});
    const std::vector<asset::BodyShapeDescription> Dressed =
        cooker::MeasureBodyShapes(Made.Skeleton, Made.Avatar, Made.Points);
    REQUIRE(Dressed.size() == 2u);
    CHECK(Dressed[1].Bone == HumanoidBoneId::Hips);
    CHECK(Dressed[1].StartRadiusM == Catch::Approx(0.10f).margin(0.01));
    CHECK(Dressed[1].EndRadiusM == Catch::Approx(0.19f).margin(0.01));
    CHECK(Dressed[1].FlatEnds);
    CHECK(Dressed[1].EndM.y == Catch::Approx(-0.39f).margin(1e-3));

    Made.Avatar.BodyShapes = Dressed;
    const core::Result<asset::HumanoidAvatarData> Read =
        asset::HumanoidAvatarFromJsonText(asset::HumanoidAvatarToJsonText(Made.Avatar));
    REQUIRE(Read);
    REQUIRE(Read->BodyShapes.size() == 2u);
    CHECK(Read->BodyShapes[1].Bone == HumanoidBoneId::Hips);
    CHECK(Read->BodyShapes[1].StartRadiusM == Catch::Approx(Dressed[1].StartRadiusM));
    CHECK(Read->BodyShapes[1].EndRadiusM == Catch::Approx(Dressed[1].EndRadiusM));
}

TEST_CASE("The cooker finds a thigh that is skinned to a helper joint under the hips", "[cooker]") {
    Body Made;
    const u32 Hips = Made.AddBone(HumanoidBoneId::Hips, -1, {0.0f, 1.0f, 0.0f});
    const u32 Thigh = Made.AddBone(HumanoidBoneId::RightUpperLeg, static_cast<i32>(Hips), {0.1f, 0.9f, 0.0f});
    Made.AddBone(HumanoidBoneId::RightLowerLeg, static_cast<i32>(Thigh), {0.1f, 0.5f, 0.0f});
    const u32 Helper = Made.AddJoint("mmd_502", static_cast<i32>(Hips), {0.1f, 0.9f, 0.0f});
    Made.AddTube(Helper, {0.1f, 0.89f, 0.0f}, 0.7f, 0.07f, 0.07f);

    const std::vector<asset::BodyShapeDescription> Shapes =
        cooker::MeasureBodyShapes(Made.Skeleton, Made.Avatar, Made.Points);
    REQUIRE(Shapes.size() == 1u);
    CHECK(Shapes[0].Bone == HumanoidBoneId::RightUpperLeg);
    CHECK(Shapes[0].EndRadiusM == Catch::Approx(0.07f).margin(1e-4));
}

TEST_CASE("The cooker measures no vertex around which the alpha cutout leaves nothing", "[cooker]") {
    std::array<asset::PbrStaticVertex, 4> Vertices{};
    Vertices[1].Position = {1.0f, 0.0f, 0.0f};
    Vertices[2].Position = {0.0f, 1.0f, 0.0f};
    Vertices[3].Position = {1.0f, 1.0f, 0.0f};
    std::array<asset::SkinnedVertexBinary, 4> Skin{};
    constexpr std::array<u32, 6> Indices{0, 1, 2, 1, 3, 2};
    std::vector<cooker::BodyPoint> Points;
    cooker::AppendBodyPoints(Vertices, Skin, Indices, std::array{0.6f, 0.0f}, Points);
    REQUIRE(Points.size() == 3u);
    CHECK(Points[2].PositionM.y == 1.0f);
    CHECK(Points[2].AreaM2 == Catch::Approx(0.1f));
}
#endif
