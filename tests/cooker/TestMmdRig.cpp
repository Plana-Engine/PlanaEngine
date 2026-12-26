#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <numbers>
#include <ranges>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/anim/MmdRigSolver.h"
#include "plana/asset/AssetTypes.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/asset/MmdRig.h"
#include "plana/core/Json.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/MmdRigCooker.h"
#endif

namespace {

using namespace plana;

constexpr u32 Root = 0;
constexpr u32 Hip = 1;
constexpr u32 Knee = 2;
constexpr u32 Ankle = 3;
constexpr u32 LegIk = 4;
constexpr u32 HipTwist = 5;
constexpr u32 RootFollower = 6;
constexpr std::array<u8, 1> IkOn{1u};

[[nodiscard]] asset::SkeletonAssetData MakeLeg() {
    asset::SkeletonAssetData Skeleton{};
    const auto Joint = [](const char* Name, i32 Parent, core::Vec3 Offset) {
        asset::SkeletonJointDescription Description{};
        Description.Name = Name;
        Description.ParentIndex = Parent;
        Description.BindTranslation = Offset;
        return Description;
    };
    Skeleton.Joints = {
        Joint("root", -1, {0.0f, 0.0f, 0.0f}),
        Joint("hip", 0, {0.0f, 0.9f, 0.0f}),
        Joint("knee", 1, {0.0f, -0.45f, 0.0f}),
        Joint("ankle", 2, {0.0f, -0.40f, 0.0f}),
        Joint("leg_ik", 0, {0.0f, 0.05f, 0.0f}),
        Joint("hip_twist", 0, {0.2f, 0.9f, 0.0f}),
        Joint("root_follower", -1, {0.0f, 0.0f, 0.5f}),
    };
    asset::MmdRigData& Rig = Skeleton.MmdRig;
    Rig.EvaluationOrder = {Root, Hip, Knee, Ankle, LegIk, HipTwist, RootFollower};
    asset::MmdIkChainDescription Chain{};
    Chain.IkJoint = LegIk;
    Chain.EffectorJoint = Ankle;
    Chain.LoopCount = 40;
    Chain.LimitAngle = 1.0f;
    Chain.Links = {
        asset::MmdIkLinkDescription{
            .Joint = Knee,
            .HasLimit = true,
            .LimitMin = {0.0087f, 0.0f, 0.0f},
            .LimitMax = {std::numbers::pi_v<f32>, 0.0f, 0.0f},
        },
        asset::MmdIkLinkDescription{.Joint = Hip},
    };
    Rig.IkChains.push_back(Chain);
    Rig.Appends.push_back(
        asset::MmdAppendDescription{.Joint = HipTwist, .Source = Hip, .Ratio = 0.5f, .Rotation = true}
    );
    Rig.Appends.push_back(
        asset::MmdAppendDescription{.Joint = RootFollower, .Source = Root, .Ratio = 1.0f, .Translation = true}
    );
    return Skeleton;
}

[[nodiscard]] std::vector<anim::JointLocalTransform> BindPose(const asset::SkeletonAssetData& Skeleton) {
    std::vector<anim::JointLocalTransform> Poses(Skeleton.Joints.size());
    for (usize Index = 0; Index < Poses.size(); ++Index) {
        Poses[Index].Translation = Skeleton.Joints[Index].BindTranslation;
    }
    return Poses;
}

[[nodiscard]] core::Vec3 ModelPosition(
    const asset::SkeletonAssetData& Skeleton,
    const std::vector<anim::JointLocalTransform>& Poses,
    u32 Joint
) {
    core::Mat4 Model{1.0f};
    std::vector<u32> Path;
    for (i32 Cursor = static_cast<i32>(Joint); Cursor >= 0;
         Cursor = Skeleton.Joints[static_cast<usize>(Cursor)].ParentIndex) {
        Path.push_back(static_cast<u32>(Cursor));
    }
    for (const u32 Step : std::views::reverse(Path)) {
        Model = Model * Poses[Step].ToMatrix();
    }
    return core::Vec3{Model[3]};
}

}  // namespace

TEST_CASE("MMD leg IK pulls the ankle onto the IK bone with the knee bending inside its hinge", "[cooker][anim][ik]") {
    const asset::SkeletonAssetData Skeleton = MakeLeg();
    std::vector<anim::JointLocalTransform> Poses = BindPose(Skeleton);
    const core::Vec3 Goal{0.05f, 0.3f, 0.12f};
    Poses[LegIk].Translation = Goal;

    anim::MmdSolveScratch Scratch{};
    anim::MmdSolveStats Stats{};
    anim::SolveMmdRig(Skeleton, IkOn, {}, Poses, Scratch, &Stats);
    CHECK(Stats.IkChainsSolved == 1u);
    CHECK(Stats.IkChainsDisabled == 0u);
    INFO("IK error " << Stats.MaxIkErrorM);
    CHECK(Stats.MaxIkErrorM < 1e-3f);
    CHECK(glm::distance(ModelPosition(Skeleton, Poses, Ankle), Goal) < 1e-3f);

    const core::Quat KneeRotation = Poses[Knee].Rotation;
    const f32 KneeAngle = 2.0f * std::atan2(KneeRotation.x, KneeRotation.w);
    CHECK(std::abs(KneeRotation.y) < 1e-5f);
    CHECK(std::abs(KneeRotation.z) < 1e-5f);
    CHECK(KneeAngle > 0.2f);
    CHECK(KneeAngle <= std::numbers::pi_v<f32>);

    SECTION("the same input gives a bit-identical pose") {
        std::vector<anim::JointLocalTransform> Again = BindPose(Skeleton);
        Again[LegIk].Translation = Goal;
        anim::MmdSolveScratch OtherScratch{};
        anim::SolveMmdRig(Skeleton, IkOn, {}, Again, OtherScratch);
        REQUIRE(Again.size() == Poses.size());
        CHECK(std::memcmp(Again.data(), Poses.data(), Poses.size() * sizeof(anim::JointLocalTransform)) == 0);
    }

    SECTION("a goal out of reach stretches the leg toward it") {
        std::vector<anim::JointLocalTransform> Far = BindPose(Skeleton);
        Far[LegIk].Translation = {0.0f, -1.0f, 0.6f};
        anim::SolveMmdRig(Skeleton, IkOn, {}, Far, Scratch, &Stats);
        const core::Vec3 Ankle3 = ModelPosition(Skeleton, Far, Ankle);
        const core::Vec3 HipPosition = ModelPosition(Skeleton, Far, Hip);
        CHECK(glm::distance(Ankle3, HipPosition) > 0.84f);
        CHECK(
            glm::dot(glm::normalize(Ankle3 - HipPosition), glm::normalize(Far[LegIk].Translation - HipPosition)) >
            0.999f
        );
    }
}

TEST_CASE("A retargeted pose keeps its legs when the MMD rig cancels the hips above them", "[cooker][anim][retarget]") {
    constexpr u32 Hips = 0;
    constexpr u32 HipCancel = 1;
    constexpr u32 Leg = 2;
    constexpr u32 LegDeform = 3;
    asset::SkeletonAssetData Skeleton{};
    Skeleton.Joints.resize(4);
    Skeleton.Joints[Hips].ParentIndex = -1;
    Skeleton.Joints[HipCancel].ParentIndex = static_cast<i32>(Hips);
    Skeleton.Joints[Leg].ParentIndex = static_cast<i32>(HipCancel);
    Skeleton.Joints[LegDeform].ParentIndex = static_cast<i32>(HipCancel);
    Skeleton.MmdRig.EvaluationOrder = {Hips, HipCancel, Leg, LegDeform};
    Skeleton.MmdRig.Appends = {
        asset::MmdAppendDescription{.Joint = HipCancel, .Source = Hips, .Ratio = -1.0f, .Rotation = true},
        asset::MmdAppendDescription{.Joint = LegDeform, .Source = Leg, .Ratio = 1.0f, .Rotation = true},
    };
    asset::HumanoidAvatarData Avatar{};
    Avatar.Bones[static_cast<usize>(asset::HumanoidBoneId::Hips)].JointIndex = static_cast<i32>(Hips);
    Avatar.Bones[static_cast<usize>(asset::HumanoidBoneId::LeftUpperLeg)].JointIndex = static_cast<i32>(Leg);

    const std::vector<u32> Skipped = anim::FindAppendsAboveHumanoidBones(Skeleton, Avatar);
    CHECK(Skipped == std::vector<u32>{0u});

    std::vector<anim::JointLocalTransform> Poses = BindPose(Skeleton);
    const core::Quat Bend = glm::angleAxis(0.4f, core::Vec3{1.0f, 0.0f, 0.0f});
    Poses[Hips].Rotation = glm::angleAxis(1.0f, core::Vec3{0.0f, 1.0f, 0.0f});
    Poses[Leg].Rotation = Bend;
    anim::MmdSolveScratch Scratch{};
    anim::SolveMmdRig(Skeleton, {}, Skipped, Poses, Scratch);
    CHECK(Poses[HipCancel].Rotation == core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    CHECK(std::abs(glm::dot(Poses[LegDeform].Rotation, Bend)) > 1.0f - 1e-6f);
}

TEST_CASE("MMD IK keys switch chains off and append bones follow their source", "[cooker][anim][ik]") {
    const asset::SkeletonAssetData Skeleton = MakeLeg();
    std::vector<anim::JointLocalTransform> Poses = BindPose(Skeleton);
    Poses[LegIk].Translation = {0.05f, 0.3f, 0.12f};
    Poses[Hip].Rotation = glm::angleAxis(0.8f, core::Vec3{1.0f, 0.0f, 0.0f});
    Poses[Root].Translation = {0.1f, 0.0f, -0.2f};

    const std::array<u8, 1> Off{0u};
    anim::MmdSolveScratch Scratch{};
    anim::MmdSolveStats Stats{};
    anim::SolveMmdRig(Skeleton, Off, {}, Poses, Scratch, &Stats);
    CHECK(Stats.IkChainsSolved == 0u);
    CHECK(Stats.IkChainsDisabled == 1u);
    CHECK(Stats.AppendsApplied == 2u);
    CHECK(Poses[Knee].Rotation == core::Quat{1.0f, 0.0f, 0.0f, 0.0f});
    const core::Quat Expected = glm::angleAxis(0.4f, core::Vec3{1.0f, 0.0f, 0.0f});
    CHECK(std::abs(glm::dot(Poses[HipTwist].Rotation, Expected)) > 1.0f - 1e-6f);
    CHECK(glm::distance(Poses[RootFollower].Translation, core::Vec3{0.1f, 0.0f, 0.3f}) < 1e-6f);

    SECTION("a clip's IK keys are sampled stepwise per chain") {
        asset::AnimationAssetData Clip{};
        Clip.DurationSec = 2.0f;
        Clip.KeyframeTimes = {0.0f, 1.0f};
        Clip.KeyframeValues = {1.0f, 0.0f};
        asset::AnimationChannelBinaryDescription Channel{};
        Channel.TargetProperty = asset::AnimationTargetProperty::IkEnabled;
        Channel.Interpolation = asset::AnimationInterpolation::Step;
        Channel.TargetJointIndex = LegIk;
        Channel.FirstTimeIndex = 0;
        Channel.FirstValueIndex = 0;
        Channel.SampleCount = 2;
        Channel.ValueArity = 1;
        Clip.Channels.push_back(Channel);
        std::vector<u8> Enabled;
        anim::SampleMmdIkEnabled(Skeleton.MmdRig, Clip, 0.5f, Enabled);
        REQUIRE(Enabled.size() == 1u);
        CHECK(Enabled[0] == 1u);
        anim::SampleMmdIkEnabled(Skeleton.MmdRig, Clip, 1.5f, Enabled);
        CHECK(Enabled[0] == 0u);
        Clip.Channels.clear();
        anim::SampleMmdIkEnabled(Skeleton.MmdRig, Clip, 1.5f, Enabled);
        CHECK(Enabled[0] == 1u);
    }
}

TEST_CASE("MMD rig JSON round-trips and rejects bad joints", "[cooker][asset]") {
    const asset::SkeletonAssetData Skeleton = MakeLeg();
    const std::string Text = asset::MmdRigToJsonText(Skeleton.MmdRig);
    core::Result<asset::MmdRigData> ParsedRig =
        asset::MmdRigFromJsonText(Text, static_cast<u32>(Skeleton.Joints.size()));
    if (!ParsedRig) {
        FAIL(ParsedRig.error().Message);
    }
    const asset::MmdRigData Parsed = std::move(ParsedRig).value();
    CHECK(Parsed.EvaluationOrder == Skeleton.MmdRig.EvaluationOrder);
    REQUIRE(Parsed.IkChains.size() == 1u);
    CHECK(Parsed.IkChains[0].EffectorJoint == Ankle);
    REQUIRE(Parsed.IkChains[0].Links.size() == 2u);
    CHECK(Parsed.IkChains[0].Links[0].HasLimit);
    CHECK(Parsed.IkChains[0].Links[0].LimitMax.x == Skeleton.MmdRig.IkChains[0].Links[0].LimitMax.x);
    CHECK_FALSE(Parsed.IkChains[0].Links[1].HasLimit);
    REQUIRE(Parsed.Appends.size() == 2u);
    CHECK(Parsed.Appends[0].Ratio == 0.5f);
    CHECK(asset::MmdRigToJsonText(Parsed) == Text);

    const core::Result<asset::MmdRigData> TooFewJoints = asset::MmdRigFromJsonText(Text, 4u);
    REQUIRE_FALSE(TooFewJoints.has_value());
    CHECK(TooFewJoints.error().Code == core::ErrorCode::InvalidData);
    CHECK_FALSE(
        asset::MmdRigFromJsonText(R"({"version":1,"order":[0],"ik":[{"joint":0,"effector":"x"}]})", 7u).has_value()
    );
    CHECK_FALSE(asset::MmdRigFromJsonText("not json", 7u).has_value());
    const core::Result<asset::MmdRigData> Misspelled =
        asset::MmdRigFromJsonText(R"({"version":1,"order":[0],"append":[{"joint":0,"source":1,"ratoi":0.5}]})", 7u);
    REQUIRE_FALSE(Misspelled.has_value());
    CHECK(Misspelled.error().Message.find("'ratoi'") != std::string::npos);
    CHECK(Misspelled.error().Message.find("append[0]") != std::string::npos);
}

#if defined(PLANA_HAS_COOKER)

TEST_CASE("Cooker builds the MMD rig from the PMX converter's extras", "[cooker]") {
    // glTF nodes 10..13 are skeleton joints 0..3; node 20 has no joint.
    const std::unordered_map<usize, u32> NodeToJoint{{10, 0u}, {11, 1u}, {12, 2u}, {13, 3u}};
    const core::Json Gltf = plana::test::ParseJsonText(R"({
        "asset": {"version": "2.0"},
        "extras": {"mmd": {
            "bones": [
                {"node": 10, "layer": 0, "after_physics": false},
                {"node": 11, "layer": 1, "after_physics": false},
                {"node": 12, "layer": 0, "after_physics": true},
                {"node": 13, "layer": 0, "after_physics": false},
                {"node": 20, "layer": 0, "after_physics": false}
            ],
            "ik": [
                {"node": 13, "target": 12, "loop_count": 30, "limit_angle": 0.5,
                 "links": [{"node": 11, "limit_min": [0.01, 0.0, 0.0], "limit_max": [3.0, 0.0, 0.0]}]},
                {"node": 13, "target": 12, "loop_count": 30, "limit_angle": 0.5, "links": [{"node": 20}]}
            ],
            "append": [
                {"node": 11, "source": 10, "ratio": -0.5, "rotation": true, "translation": false, "local": false},
                {"node": 20, "source": 10, "ratio": 1.0, "rotation": true, "translation": false, "local": false}
            ]
        }}
    })");
    core::Result<asset::MmdRigData> Rig = cooker::BuildMmdRigFromGltfExtras(Gltf, NodeToJoint);
    REQUIRE(Rig);
    CHECK(Rig->EvaluationOrder == std::vector<u32>{0u, 3u, 1u, 2u});
    REQUIRE(Rig->IkChains.size() == 1u);
    CHECK(Rig->IkChains[0].IkJoint == 3u);
    CHECK(Rig->IkChains[0].EffectorJoint == 2u);
    CHECK(Rig->IkChains[0].LoopCount == 30u);
    REQUIRE(Rig->IkChains[0].Links.size() == 1u);
    CHECK(Rig->IkChains[0].Links[0].HasLimit);
    REQUIRE(Rig->Appends.size() == 1u);
    CHECK(Rig->Appends[0].Ratio == -0.5f);

    Rig = cooker::BuildMmdRigFromGltfExtras(plana::test::ParseJsonText(R"({"asset":{}})"), NodeToJoint);
    REQUIRE(Rig);
    CHECK(Rig->IsEmpty());

    Rig = cooker::BuildMmdRigFromGltfExtras(
        plana::test::ParseJsonText(R"({"extras": {"mmd": {"ik": [{"node": 13, "loop_count": "many"}]}}})"),
        NodeToJoint
    );
    REQUIRE_FALSE(Rig);
    CHECK(Rig.error().Message.find("extras.mmd.ik[0].loop_count") != std::string::npos);
    Rig = cooker::BuildMmdRigFromGltfExtras(
        plana::test::ParseJsonText(R"({"extras": {"mmd": {"append": [{"node": 11, "ratoi": 0.5}]}}})"),
        NodeToJoint
    );
    REQUIRE_FALSE(Rig);
    CHECK(Rig.error().Message.find("ratoi") != std::string::npos);
    // A limit angle of zero or below falls back to the PMX default of 2 radians; loop counts clamp to 1..1024.
    Rig = cooker::BuildMmdRigFromGltfExtras(
        plana::test::ParseJsonText(R"({"extras": {"mmd": {"ik": [
            {"node": 13, "target": 12, "limit_angle": 0.0, "loop_count": 0, "links": [{"node": 11}]},
            {"node": 13, "target": 12, "limit_angle": -1.0, "loop_count": 5000, "links": [{"node": 11}]},
            {"node": 13, "target": 12, "limit_angle": 0.25, "links": [{"node": 11}]}
        ]}}})"),
        NodeToJoint
    );
    REQUIRE(Rig);
    REQUIRE(Rig->IkChains.size() == 3u);
    CHECK(Rig->IkChains[0].LimitAngle == 2.0f);
    CHECK(Rig->IkChains[0].LoopCount == 1u);
    CHECK(Rig->IkChains[1].LimitAngle == 2.0f);
    CHECK(Rig->IkChains[1].LoopCount == 1024u);
    CHECK(Rig->IkChains[2].LimitAngle == 0.25f);
    CHECK(Rig->IkChains[2].LoopCount == 40u);
    Rig = cooker::BuildMmdRigFromGltfExtras(
        plana::test::ParseJsonText(R"({"extras": {"author": "someone", "mmd": {"bones": [{"node": 10}]}}})"),
        NodeToJoint
    );
    REQUIRE(Rig);
    CHECK(Rig->EvaluationOrder == std::vector<u32>{0u});
}

TEST_CASE("Cooker reads every key the PMX converter writes into extras.mmd", "[cooker]") {
    const std::unordered_map<usize, u32> NodeToJoint{{10, 0u}, {11, 1u}, {12, 2u}, {13, 3u}};
    core::Json Gltf = plana::test::ParseJsonText(R"({
        "asset": {"version": "2.0"},
        "extras": {"mmd": {
            "version": 1,
            "source": {"pmx_version": 2.0, "name": "model", "name_en": "Model"},
            "bones": [
                {"node": 10, "name": "center", "name_sjis": "835a8393835e815b", "layer": 0, "after_physics": false},
                {"node": 11, "name": "leg_l", "name_sjis": "8db691ab", "layer": 0, "after_physics": false},
                {"node": 12, "name": "knee_l", "name_sjis": "8db682d082b4", "layer": 0, "after_physics": false},
                {"node": 13, "name": "leg_ik_l", "name_sjis": "8db691ab8268826a", "layer": 1, "after_physics": false}
            ],
            "ik": [
                {"node": 13, "name": "leg_ik_l", "target": 12, "loop_count": 40, "limit_angle": 2.0,
                 "links": [{"node": 11, "limit_min": [0.01, 0.0, 0.0], "limit_max": [3.0, 0.0, 0.0]}, {"node": 10}]}
            ],
            "append": [
                {"node": 11, "name": "leg_l", "source": 10, "ratio": 0.5, "rotation": true, "translation": false,
                 "local": false}
            ],
            "rigid_bodies": [
                {"name": "hair", "node": 12, "group": 1, "collides_with": [0, 2], "shape": "capsule", "size": [0.1, 0.4],
                 "position": [0.0, 1.5, 0.0], "rotation": [0.0, 0.0, 0.0], "mass": 1.0, "linear_damping": 0.5,
                 "angular_damping": 0.5, "restitution": 0.0, "friction": 0.5, "mode": "dynamic"}
            ],
            "joints": [
                {"name": "hair_joint", "rigid_a": 0, "rigid_b": 0, "position": [0.0, 1.5, 0.0], "rotation": [0.0, 0.0, 0.0],
                 "translation_min": [0.0, 0.0, 0.0], "translation_max": [0.0, 0.0, 0.0],
                 "rotation_min": [-0.5, 0.0, 0.0], "rotation_max": [0.5, 0.0, 0.0],
                 "spring_translation": [0.0, 0.0, 0.0], "spring_rotation": [0.0, 0.0, 0.0]}
            ],
            "morphs": [
                {"name": "a", "name_sjis": "82a0", "name_en": "a", "panel": 3, "kind": "vertex", "target": 0}
            ]
        }}
    })");
    core::Result<asset::MmdRigData> Rig = cooker::BuildMmdRigFromGltfExtras(Gltf, NodeToJoint);
    REQUIRE(Rig);
    CHECK(Rig->EvaluationOrder == std::vector<u32>{0u, 1u, 2u, 3u});
    REQUIRE(Rig->IkChains.size() == 1u);
    CHECK(Rig->IkChains[0].Links.size() == 2u);
    REQUIRE(Rig->Appends.size() == 1u);
    CHECK(Rig->Appends[0].Ratio == 0.5f);

    Gltf["extras"]["mmd"]["bones"][0]["nmae"] = "typo";
    Rig = cooker::BuildMmdRigFromGltfExtras(Gltf, NodeToJoint);
    REQUIRE_FALSE(Rig);
    CHECK(Rig.error().Code == core::ErrorCode::InvalidData);
    CHECK(Rig.error().Message.find("extras.mmd.bones[0]") != std::string::npos);
    CHECK(Rig.error().Message.find("'nmae'") != std::string::npos);
}

#endif
