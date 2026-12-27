#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <numbers>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "GameplayWriteKey.h"
#include "PlayerInputGameModule.h"
#include "TestAnimationGraphs.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobPool.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/SpringBoneCooker.h"
#endif

namespace {

using namespace plana;

void AddJoint(asset::SkeletonAssetData& Skeleton, const char* Name, i32 Parent, const core::Vec3& Translation) {
    asset::SkeletonJointDescription Joint{};
    Joint.Name = Name;
    Joint.ParentIndex = Parent;
    Joint.BindTranslation = Translation;
    Skeleton.Joints.push_back(std::move(Joint));
}

void FinalizeInverseBinds(asset::SkeletonAssetData& Skeleton) {
    std::vector<core::Mat4> BindModel;
    asset::ComputeSkeletonBindModelMatrices(Skeleton, BindModel);
    for (usize Index = 0; Index < Skeleton.Joints.size(); ++Index) {
        Skeleton.Joints[Index].InverseBindMatrix = glm::inverse(BindModel[Index]);
    }
}

constexpr usize HeadJoint = 1;
constexpr usize HairAJoint = 2;
constexpr usize HairDJoint = 5;
constexpr usize RibAJoint = 6;
constexpr usize RibCJoint = 8;
constexpr usize LegJoint = 9;

[[nodiscard]] asset::SkeletonAssetData BuildTestSkeleton() {
    asset::SkeletonAssetData Skeleton{};
    Skeleton.LogicalPath = "test/springbone_skeleton";
    AddJoint(Skeleton, "Root", -1, core::Vec3{0.0f, 0.0f, 0.0f});
    AddJoint(Skeleton, "Head", 0, core::Vec3{0.0f, 1.5f, 0.0f});
    AddJoint(Skeleton, "HairA", 1, core::Vec3{0.0f, 0.1f, -0.1f});
    AddJoint(Skeleton, "HairB", 2, core::Vec3{0.0f, -0.15f, 0.0f});
    AddJoint(Skeleton, "HairC", 3, core::Vec3{0.0f, -0.15f, 0.0f});
    AddJoint(Skeleton, "HairD", 4, core::Vec3{0.0f, -0.15f, 0.0f});
    AddJoint(Skeleton, "RibA", 1, core::Vec3{0.1f, 0.0f, 0.0f});
    AddJoint(Skeleton, "RibB", 6, core::Vec3{0.15f, 0.0f, 0.0f});
    AddJoint(Skeleton, "RibC", 7, core::Vec3{0.15f, 0.0f, 0.0f});
    AddJoint(Skeleton, "Leg", 0, core::Vec3{0.0f, 1.45f, -0.35f});
    FinalizeInverseBinds(Skeleton);
    return Skeleton;
}

[[nodiscard]] asset::SpringBoneJointDescription MakeSpringJoint(
    const char* Name,
    f32 Stiffness,
    f32 GravityPower,
    f32 DragForce,
    f32 HitRadius
) {
    asset::SpringBoneJointDescription Joint{};
    Joint.JointName = Name;
    Joint.Stiffness = Stiffness;
    Joint.GravityPower = GravityPower;
    Joint.DragForce = DragForce;
    Joint.HitRadius = HitRadius;
    return Joint;
}

[[nodiscard]] asset::SpringBoneSpringDescription MakeHairSpring(f32 Stiffness, f32 GravityPower, f32 DragForce) {
    asset::SpringBoneSpringDescription Spring{};
    Spring.Name = "Hair";
    for (const char* Name : {"HairA", "HairB", "HairC", "HairD"}) {
        Spring.Joints.push_back(MakeSpringJoint(Name, Stiffness, GravityPower, DragForce, 0.0f));
    }
    return Spring;
}

[[nodiscard]] asset::SpringBoneSpringDescription MakeRibbonSpring(
    f32 Stiffness,
    f32 GravityPower,
    f32 DragForce,
    f32 HitRadius
) {
    asset::SpringBoneSpringDescription Spring{};
    Spring.Name = "Ribbon";
    for (const char* Name : {"RibA", "RibB", "RibC"}) {
        Spring.Joints.push_back(MakeSpringJoint(Name, Stiffness, GravityPower, DragForce, HitRadius));
    }
    return Spring;
}

[[nodiscard]] anim::SpringBoneTuningParams MakeCalmTuning() {
    anim::SpringBoneTuningParams Tuning{};
    Tuning.Wind.Strength = 0.0f;
    Tuning.Wind.GustStrength = 0.0f;
    return Tuning;
}

// Standalone pose evaluation + solver driver (no AnimationEngine / Runtime).
struct SolverHarness {
    asset::SkeletonAssetData Skeleton = BuildTestSkeleton();
    std::vector<anim::JointLocalTransform> LocalPoses;
    std::vector<core::Mat4> RestModel;
    std::vector<core::Mat4> Model;
    std::vector<core::Mat4> Skin;
    anim::SpringBoneRig Rig;
    anim::SpringBoneSimState State;
    anim::SpringBoneTuningParams Tuning = MakeCalmTuning();
    anim::SpringBoneStepInput Input;

    explicit SolverHarness(const asset::SpringBoneSetDescription& Description) {
        LocalPoses.resize(Skeleton.Joints.size());
        for (usize Index = 0; Index < Skeleton.Joints.size(); ++Index) {
            LocalPoses[Index].Translation = Skeleton.Joints[Index].BindTranslation;
            LocalPoses[Index].Rotation = Skeleton.Joints[Index].BindRotation;
            LocalPoses[Index].Scale = Skeleton.Joints[Index].BindScale;
        }
        anim::BuildSpringBoneRig(Skeleton, Description, 512u, Rig);
        anim::PrepareSpringBoneSimulation(Rig, State);
        Input.DeltaSec = 1.0f / 60.0f;
        Input.TickSec = 1.0f / 60.0f;
    }

    void EvaluateRestPose() {
        const usize Count = Skeleton.Joints.size();
        RestModel.resize(Count);
        Model.resize(Count);
        Skin.resize(Count);
        for (usize Index = 0; Index < Count; ++Index) {
            const i32 Parent = Skeleton.Joints[Index].ParentIndex;
            const core::Mat4 Local = LocalPoses[Index].ToMatrix();
            RestModel[Index] = (Parent >= 0) ? (RestModel[static_cast<usize>(Parent)] * Local) : Local;
            Model[Index] = RestModel[Index];
            Skin[Index] = Model[Index] * Skeleton.Joints[Index].InverseBindMatrix;
        }
    }

    void Tick() {
        EvaluateRestPose();
        Input.SimTimeSec += static_cast<f64>(Input.DeltaSec);
        anim::StepSpringBones(Skeleton, Tuning, Input, LocalPoses, Model, Skin, Rig, State);
    }

    [[nodiscard]] core::Vec3 JointPosition(usize Index) const {
        return core::Vec3{Model[Index][3]};
    }
    [[nodiscard]] core::Vec3 RestPosition(usize Index) const {
        return core::Vec3{RestModel[Index][3]};
    }

    [[nodiscard]] f32 MaxBoneLengthError() const {
        f32 MaxError = 0.0f;
        for (usize Index = 0; Index < Skeleton.Joints.size(); ++Index) {
            const i32 Parent = Skeleton.Joints[Index].ParentIndex;
            if (Parent < 0) {
                continue;
            }
            const f32 Length = glm::length(JointPosition(Index) - JointPosition(static_cast<usize>(Parent)));
            const f32 RestLength = glm::length(RestPosition(Index) - RestPosition(static_cast<usize>(Parent)));
            MaxError = std::max(MaxError, std::abs(Length - RestLength));
        }
        return MaxError;
    }

    [[nodiscard]] f32 MaxDeviationFromRest() const {
        f32 MaxError = 0.0f;
        for (usize Index = 0; Index < Skeleton.Joints.size(); ++Index) {
            MaxError = std::max(MaxError, glm::length(JointPosition(Index) - RestPosition(Index)));
        }
        return MaxError;
    }
};

[[nodiscard]] f32 DistanceToSegment(const core::Vec3& Point, const core::Vec3& SegmentA, const core::Vec3& SegmentB) {
    const core::Vec3 Segment = SegmentB - SegmentA;
    const f32 LengthSquared = glm::dot(Segment, Segment);
    const f32 Param =
        (LengthSquared > 1e-12f) ? std::clamp(glm::dot(Point - SegmentA, Segment) / LengthSquared, 0.0f, 1.0f) : 0.0f;
    return glm::length(Point - (SegmentA + Segment * Param));
}

[[nodiscard]] u64 HashSkinningPalettes(const runtime::Runtime& Engine) {
    u64 Hash = 0xCBF29CE484222325ULL;
    const auto Mix = [&Hash](u32 Bits) {
        Hash ^= static_cast<u64>(Bits);
        Hash *= 0x100000001B3ULL;
    };
    for (const world::EntityId Entity : Engine.GetWorld().GetAliveEntitiesSorted()) {
        const auto Palette = plana::anim::FindSkinningPalette(Engine.GetWorld(), Entity);
        Mix(static_cast<u32>(Palette.size()));
        for (const core::Mat4& Matrix : Palette) {
            for (i32 Column = 0; Column < 4; ++Column) {
                for (i32 Row = 0; Row < 4; ++Row) {
                    u32 Bits = 0;
                    const f32 Value = Matrix[Column][Row];
                    std::memcpy(&Bits, &Value, sizeof(Bits));
                    Mix(Bits);
                }
            }
        }
    }
    return Hash;
}

[[nodiscard]] runtime::RuntimeConfig MakeHumanoidShowcaseConfig(const char* InstanceName, u32 WorkerThreads) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = InstanceName;
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.RandomSeed = 0x504C414E415F4D36ULL;
    Config.DeterministicClock = true;
    Config.WorkerThreads = WorkerThreads;
    Config.EnableHotReload = false;
    return Config;
}

}  // namespace

#if defined(PLANA_HAS_COOKER)
namespace {

[[nodiscard]] asset::SkeletonAssetData MakeHairSkeleton() {
    // Skeleton: Root -> Head -> HairA -> { HairB -> HairC, HairSide }. glTF node 6 (tail end) is not skinned.
    asset::SkeletonAssetData Skeleton{};
    Skeleton.LogicalPath = "test/skeleton";
    AddJoint(Skeleton, "Root", -1, core::Vec3{0.0f, 0.0f, 0.0f});
    AddJoint(Skeleton, "Head", 0, core::Vec3{0.0f, 1.5f, 0.0f});
    AddJoint(Skeleton, "HairA", 1, core::Vec3{0.0f, 0.1f, -0.1f});
    AddJoint(Skeleton, "HairB", 2, core::Vec3{0.0f, -0.15f, 0.0f});
    AddJoint(Skeleton, "HairC", 3, core::Vec3{0.0f, -0.15f, 0.0f});
    AddJoint(Skeleton, "HairSide", 2, core::Vec3{0.12f, 0.0f, 0.0f});
    FinalizeInverseBinds(Skeleton);
    return Skeleton;
}

[[nodiscard]] std::unordered_map<usize, u32> HairNodeToJoint() {
    return {{0u, 0u}, {1u, 1u}, {2u, 2u}, {3u, 3u}, {4u, 4u}, {5u, 5u}};
}

constexpr std::string_view Vrm1HairSprings = R"({
            "nodes": [
                {"name": "Root"}, {"name": "Head"}, {"name": "HairA"}, {"name": "HairB"}, {"name": "HairC"},
                {"name": "HairSide"}, {"name": "HairTailEnd", "translation": [0.0, -0.1, 0.0]}
            ],
            "extensions": {"VRMC_springBone": {
                "specVersion": "1.0",
                "colliders": [
                    {"node": 1, "shape": {"sphere": {"offset": [0.0, 0.1, 0.02], "radius": 0.09}}},
                    {"node": 0, "shape": {"capsule": {"offset": [0.0, 1.0, 0.0], "radius": 0.12, "tail": [0.0, 1.3, 0.0]}}},
                    {"node": 99, "shape": {"sphere": {"radius": 0.1}}}
                ],
                "colliderGroups": [
                    {"name": "HeadGroup", "colliders": [0, 2]},
                    {"name": "BodyGroup", "colliders": [1]}
                ],
                "springs": [{
                    "name": "Hair",
                    "center": 1,
                    "colliderGroups": [0, 1],
                    "joints": [
                        {"node": 2, "hitRadius": 0.02, "stiffness": 0.8, "gravityPower": 0.3,
                         "gravityDir": [0.6, -0.8, 0.0], "dragForce": 0.4},
                        {"node": 3, "hitRadius": 0.015, "stiffness": 0.7, "gravityPower": 0.2, "dragForce": 0.35,
                         "extras": {"plana": {"maxAngle": 0.5, "posePull": 0.1, "sideJoints": [2, 99]}}},
                        {"node": 4, "extras": {"plana": {"rigid": true}}},
                        {"node": 6}
                    ]
                }]
            }}
        })";

[[nodiscard]] cooker::VrmRawSpringBoneData ExtractSpringBones(std::string_view GltfText) {
    core::Result<cooker::VrmRawSpringBoneData> Extracted =
        cooker::ExtractVrmSpringBones(plana::test::ParseJsonText(GltfText));
    REQUIRE(Extracted);
    return *std::move(Extracted);
}

}  // namespace

TEST_CASE("VRM 1.0 spring bones cook to springs, joints and colliders", "[asset][cooker][springbone]") {
    const asset::SkeletonAssetData Skeleton = MakeHairSkeleton();
    const cooker::VrmRawSpringBoneData Raw = ExtractSpringBones(Vrm1HairSprings);
    CHECK_FALSE(Raw.FromVrm0);
    REQUIRE(Raw.Colliders.size() == 3u);
    REQUIRE(Raw.Springs.size() == 1u);
    CHECK(Raw.Springs[0].Joints.size() == 4u);
    CHECK(Raw.Springs[0].CenterNodeIndex == 1);

    const asset::SpringBoneSetDescription Set = cooker::BuildCookedSpringBones(Raw, Skeleton, HairNodeToJoint(), false);
    REQUIRE(Set.Colliders.size() == 2u);  // collider on unknown node 99 dropped
    CHECK(Set.Colliders[0].JointName == "Head");
    CHECK(Set.Colliders[0].Shape == asset::SpringBoneColliderShape::Sphere);
    CHECK(Set.Colliders[0].Offset.z == Catch::Approx(0.02f));
    CHECK(Set.Colliders[0].Radius == Catch::Approx(0.09f));
    CHECK(Set.Colliders[1].JointName == "Root");
    CHECK(Set.Colliders[1].Shape == asset::SpringBoneColliderShape::Capsule);
    CHECK(Set.Colliders[1].Tail.y == Catch::Approx(1.3f));

    REQUIRE(Set.ColliderGroups.size() == 2u);
    CHECK(Set.ColliderGroups[0].Name == "HeadGroup");
    CHECK(Set.ColliderGroups[0].ColliderIndices == std::vector<u32>{0u});
    CHECK(Set.ColliderGroups[1].ColliderIndices == std::vector<u32>{1u});

    REQUIRE(Set.Springs.size() == 1u);
    const asset::SpringBoneSpringDescription& Spring = Set.Springs[0];
    CHECK(Spring.Name == "Hair");
    CHECK(Spring.CenterJointName == "Head");
    CHECK(Spring.ColliderGroupIndices == std::vector<u32>{0u, 1u});
    REQUIRE(Spring.Joints.size() == 3u);
    CHECK(Spring.Joints[0].JointName == "HairA");
    CHECK(Spring.Joints[0].HitRadius == Catch::Approx(0.02f));
    CHECK(Spring.Joints[0].Stiffness == Catch::Approx(0.8f));
    CHECK(Spring.Joints[0].GravityPower == Catch::Approx(0.3f));
    CHECK(Spring.Joints[0].GravityDirection.x == Catch::Approx(0.6f));
    CHECK(Spring.Joints[0].GravityDirection.y == Catch::Approx(-0.8f));
    CHECK(Spring.Joints[0].DragForce == Catch::Approx(0.4f));
    CHECK(Spring.Joints[1].JointName == "HairB");
    // Plana extension: MMD joint rotation limit carried by the PMX converter.
    CHECK(Spring.Joints[0].MaxAngleRad == 0.0f);
    CHECK(Spring.Joints[1].MaxAngleRad == Catch::Approx(0.5f));
    CHECK(Spring.Joints[0].PullTowardPose == 0.0f);
    CHECK(Spring.Joints[1].PullTowardPose == Catch::Approx(0.1f));
    CHECK(Spring.Joints[0].SideJointNames.empty());
    CHECK(Spring.Joints[1].SideJointNames == std::vector<std::string>{"HairA"});
    CHECK_FALSE(Spring.Joints[1].TurnsWithParent);
    CHECK(Spring.Joints[2].TurnsWithParent);
    // VRM 1.0 defaults for omitted joint parameters.
    CHECK(Spring.Joints[2].JointName == "HairC");
    CHECK(Spring.Joints[2].Stiffness == Catch::Approx(1.0f));
    CHECK(Spring.Joints[2].DragForce == Catch::Approx(0.5f));
    CHECK(Spring.Joints[2].GravityDirection.y == Catch::Approx(-1.0f));
    CHECK(Spring.EndTailLocalOffset.y == Catch::Approx(-0.1f));
}

TEST_CASE("A model turned to face forward turns its spring gravity and colliders", "[asset][cooker][springbone]") {
    const asset::SkeletonAssetData Skeleton = MakeHairSkeleton();
    const cooker::VrmRawSpringBoneData Raw = ExtractSpringBones(Vrm1HairSprings);
    const asset::SpringBoneSetDescription Flipped =
        cooker::BuildCookedSpringBones(Raw, Skeleton, HairNodeToJoint(), true);
    REQUIRE(Flipped.Springs.size() == 1u);
    CHECK(Flipped.Springs[0].Joints[0].GravityDirection.x == Catch::Approx(-0.6f));
    CHECK(Flipped.Springs[0].Joints[0].GravityDirection.y == Catch::Approx(-0.8f));
    CHECK(Flipped.Colliders[0].Offset.z == Catch::Approx(0.02f));
}

TEST_CASE("Cooked spring bones survive a round trip through the avatar file", "[asset][cooker][springbone]") {
    const asset::SkeletonAssetData Skeleton = MakeHairSkeleton();
    const cooker::VrmRawSpringBoneData Raw = ExtractSpringBones(Vrm1HairSprings);
    const asset::SpringBoneSetDescription Set = cooker::BuildCookedSpringBones(Raw, Skeleton, HairNodeToJoint(), false);
    asset::HumanoidAvatarData Avatar{};
    Avatar.SkeletonLogicalPath = Skeleton.LogicalPath;
    Avatar.SpringBones = Set;
    const std::string JsonText = asset::HumanoidAvatarToJsonText(Avatar);
    const core::Json Parsed = plana::test::ParseJsonText(JsonText);
    REQUIRE(Parsed.Contains("SpringBones"));
    CHECK(Parsed["SpringBones"]["Colliders"].Size() == 2u);
    CHECK(Parsed["SpringBones"]["Colliders"][1]["Shape"] == "capsule");
    CHECK(Parsed["SpringBones"]["Springs"][0]["Joints"][0]["JointName"] == "HairA");
    CHECK_FALSE(Parsed["SpringBones"]["Springs"][0]["Joints"][0].Contains("MaxAngleRad"));
    CHECK(
        test::ValueOf(Parsed["SpringBones"]["Springs"][0]["Joints"][1]["MaxAngleRad"].AsF32()) == Catch::Approx(0.5f)
    );
    CHECK_FALSE(Parsed["SpringBones"]["Springs"][0]["Joints"][0].Contains("PosePull"));
    CHECK(test::ValueOf(Parsed["SpringBones"]["Springs"][0]["Joints"][1]["PosePull"].AsF32()) == Catch::Approx(0.1f));
    CHECK_FALSE(Parsed["SpringBones"]["Springs"][0]["Joints"][1].Contains("Rigid"));
    CHECK(Parsed["SpringBones"]["Springs"][0]["Joints"][2]["Rigid"] == true);

    core::Result<asset::HumanoidAvatarData> ReloadedAvatar = asset::HumanoidAvatarFromJsonText(JsonText, &Skeleton);
    if (!ReloadedAvatar) {
        FAIL(ReloadedAvatar.error().Message);
    }
    const asset::HumanoidAvatarData Reloaded = std::move(ReloadedAvatar).value();
    REQUIRE(Reloaded.SpringBones.Springs.size() == 1u);
    CHECK(Reloaded.SpringBones.TotalJointCount() == 3u);
    CHECK(Reloaded.SpringBones.Colliders.size() == 2u);
    CHECK(Reloaded.SpringBones.Colliders[0].JointIndex == 1);
    CHECK(Reloaded.SpringBones.Colliders[1].Shape == asset::SpringBoneColliderShape::Capsule);
    CHECK(Reloaded.SpringBones.Colliders[1].Tail.y == Catch::Approx(1.3f));
    CHECK(Reloaded.SpringBones.Springs[0].Joints[2].JointIndex == 4);
    CHECK(Reloaded.SpringBones.Springs[0].CenterJointIndex == 1);
    CHECK(Reloaded.SpringBones.Springs[0].EndTailLocalOffset.y == Catch::Approx(-0.1f));
    CHECK(Reloaded.SpringBones.Springs[0].Joints[0].GravityDirection.x == Catch::Approx(0.6f));
    CHECK(Reloaded.SpringBones.Springs[0].Joints[0].MaxAngleRad == 0.0f);
    CHECK(Reloaded.SpringBones.Springs[0].Joints[1].MaxAngleRad == Catch::Approx(0.5f));
    CHECK(Reloaded.SpringBones.Springs[0].Joints[1].PullTowardPose == Catch::Approx(0.1f));
    CHECK(Reloaded.SpringBones.Springs[0].Joints[1].SideJointNames == std::vector<std::string>{"HairA"});
    CHECK_FALSE(Reloaded.SpringBones.Springs[0].Joints[1].TurnsWithParent);
    CHECK(Reloaded.SpringBones.Springs[0].Joints[2].TurnsWithParent);

    core::Json LegacyJson = Parsed;
    LegacyJson.Erase("SpringBones");
    core::Result<asset::HumanoidAvatarData> LegacyAvatar =
        asset::HumanoidAvatarFromJsonText(core::ToCompactJsonText(LegacyJson), &Skeleton);
    REQUIRE(LegacyAvatar.has_value());
    const asset::HumanoidAvatarData Legacy = std::move(LegacyAvatar).value();
    CHECK(Legacy.SpringBones.IsEmpty());
    CHECK_FALSE(plana::test::ParseJsonText(asset::HumanoidAvatarToJsonText(Legacy)).Contains("SpringBones"));
}

TEST_CASE("VRM 0.x secondaryAnimation cooks to one spring per branch", "[asset][cooker][springbone]") {
    const asset::SkeletonAssetData Skeleton = MakeHairSkeleton();
    const core::Json Gltf = plana::test::ParseJsonText(R"({
            "extensions": {"VRM": {"secondaryAnimation": {
                "boneGroups": [{
                    "comment": "Hair", "stiffiness": 0.6, "gravityPower": 0.2,
                    "gravityDir": {"x": 0.6, "y": -0.8, "z": 0.0}, "dragForce": 0.3, "center": -1,
                    "hitRadius": 0.03, "bones": [2], "colliderGroups": [0]
                }],
                "colliderGroups": [
                    {"node": 1, "colliders": [
                        {"offset": {"x": 0.01, "y": 0.1, "z": 0.02}, "radius": 0.09},
                        {"offset": {"x": 0.0, "y": -0.05, "z": 0.0}, "radius": 0.05}
                    ]}
                ]
            }}}
        })");

    const core::Result<cooker::VrmRawSpringBoneData> Extracted = cooker::ExtractVrmSpringBones(Gltf);
    REQUIRE(Extracted);
    const cooker::VrmRawSpringBoneData& Raw = *Extracted;
    CHECK(Raw.FromVrm0);
    REQUIRE(Raw.Colliders.size() == 2u);
    // Unity left-handed node-local offset -> glTF right-handed node-local offset (Z flipped).
    CHECK(Raw.Colliders[0].Offset.x == Catch::Approx(0.01f));
    CHECK(Raw.Colliders[0].Offset.z == Catch::Approx(-0.02f));
    REQUIRE(Raw.Springs.size() == 1u);
    CHECK(Raw.Springs[0].ExpandDescendants);

    // VRM 0.x models already face the engine's forward (-Z), so the cooker does not turn them.
    const asset::SpringBoneSetDescription Set = cooker::BuildCookedSpringBones(Raw, Skeleton, HairNodeToJoint(), false);
    REQUIRE(Set.Colliders.size() == 2u);
    CHECK(Set.Colliders[0].JointName == "Head");
    CHECK(Set.Colliders[0].Offset.z == Catch::Approx(-0.02f));
    REQUIRE(Set.ColliderGroups.size() == 1u);
    CHECK(Set.ColliderGroups[0].ColliderIndices == std::vector<u32>{0u, 1u});

    REQUIRE(Set.Springs.size() == 2u);
    CHECK(Set.Springs[0].Name == "Hair#0");
    REQUIRE(Set.Springs[0].Joints.size() == 3u);
    CHECK(Set.Springs[0].Joints[0].JointName == "HairA");
    CHECK(Set.Springs[0].Joints[2].JointName == "HairC");
    CHECK(Set.Springs[1].Name == "Hair#1");
    REQUIRE(Set.Springs[1].Joints.size() == 1u);
    CHECK(Set.Springs[1].Joints[0].JointName == "HairSide");
    for (const asset::SpringBoneSpringDescription& Spring : Set.Springs) {
        CHECK(Spring.ColliderGroupIndices == std::vector<u32>{0u});
        CHECK(Spring.CenterJointName.empty());
        CHECK(glm::length(Spring.EndTailLocalOffset) == Catch::Approx(0.07f).margin(1e-5));
        for (const asset::SpringBoneJointDescription& Joint : Spring.Joints) {
            CHECK(Joint.Stiffness == Catch::Approx(0.6f));
            CHECK(Joint.GravityPower == Catch::Approx(0.2f));
            CHECK(Joint.DragForce == Catch::Approx(0.3f));
            CHECK(Joint.HitRadius == Catch::Approx(0.03f));
            CHECK(Joint.GravityDirection.x == Catch::Approx(0.6f));
            CHECK(Joint.GravityDirection.y == Catch::Approx(-0.8f));
        }
    }
    CHECK(Set.Springs[0].EndTailLocalOffset.y == Catch::Approx(-0.07f).margin(1e-5));
    CHECK(Set.Springs[1].EndTailLocalOffset.x == Catch::Approx(0.07f).margin(1e-5));
}

TEST_CASE("A glTF without VRM data has no spring bones", "[asset][cooker][springbone]") {
    const core::Result<cooker::VrmRawSpringBoneData> Extracted =
        cooker::ExtractVrmSpringBones(plana::test::ParseJsonText(R"({"nodes": []})"));
    REQUIRE(Extracted);
    const cooker::VrmRawSpringBoneData& Raw = *Extracted;
    CHECK(Raw.IsEmpty());
}

TEST_CASE("Raw spring bones keep node 0 and drop out-of-range indices", "[asset][cooker][springbone]") {
    const core::Json Vrm1 = plana::test::ParseJsonText(R"({
            "nodes": [{"translation": [0.0, 0.25, 0.0]}, {"matrix": [1,0,0,0, 0,1,0,0, 0,0,1,0, 0.5,0,0,1]}],
            "extensions": {"VRMC_springBone": {
                "colliders": [{"node": 0, "shape": {"sphere": {"radius": 0.1}}}],
                "colliderGroups": [{"name": "G", "colliders": [0, 1]}],
                "springs": [{"colliderGroups": [0, 1], "joints": [{"node": 0}, {"node": 1}, {"node": 7}, {"node": -1}]}]
            }}
        })");
    const core::Result<cooker::VrmRawSpringBoneData> Extracted = cooker::ExtractVrmSpringBones(Vrm1);
    REQUIRE(Extracted);
    const cooker::VrmRawSpringBoneData& Raw = *Extracted;
    CHECK(Raw.ColliderGroups[0].ColliderIndices == std::vector<u32>{0u});
    REQUIRE(Raw.Springs.size() == 1u);
    CHECK(Raw.Springs[0].ColliderGroupIndices == std::vector<u32>{0u});
    // Node 0 is a real node; -1 is dropped; node 7 has no glTF node and no translation.
    REQUIRE(Raw.Springs[0].Joints.size() == 3u);
    CHECK(Raw.Springs[0].Joints[0].NodeIndex == 0);
    CHECK(Raw.Springs[0].Joints[0].NodeLocalTranslation.y == Catch::Approx(0.25f));
    CHECK(Raw.Springs[0].Joints[1].NodeLocalTranslation.x == Catch::Approx(0.5f));
    CHECK(Raw.Springs[0].Joints[2].NodeLocalTranslation == core::Vec3{0.0f, 0.0f, 0.0f});

    const core::Json Vrm0 = plana::test::ParseJsonText(R"({"extensions": {"VRM": {"secondaryAnimation": {
            "colliderGroups": [
                {"node": 0, "colliders": [{"radius": 0.1}]},
                {"node": -1, "colliders": [{"radius": 0.2}]}
            ],
            "boneGroups": [{"comment": "A", "bones": [0, -1]}, {"bones": [1]}]
        }}}})");
    const core::Result<cooker::VrmRawSpringBoneData> ExtractedVrm0 = cooker::ExtractVrmSpringBones(Vrm0);
    REQUIRE(ExtractedVrm0);
    const cooker::VrmRawSpringBoneData& RawVrm0 = *ExtractedVrm0;
    REQUIRE(RawVrm0.ColliderGroups.size() == 2u);
    CHECK(RawVrm0.ColliderGroups[0].Name == "collider_group_0");
    CHECK(RawVrm0.ColliderGroups[1].Name == "collider_group_1");
    CHECK(RawVrm0.ColliderGroups[0].ColliderIndices.size() == 1u);
    CHECK(RawVrm0.ColliderGroups[1].ColliderIndices.empty());
    REQUIRE(RawVrm0.Springs.size() == 2u);
    REQUIRE(RawVrm0.Springs[0].Joints.size() == 1u);
    CHECK(RawVrm0.Springs[0].Joints[0].NodeIndex == 0);
    CHECK(RawVrm0.Springs[1].Name == "bone_group_1");
}

TEST_CASE("Wrong types in VRM spring bones fail with the JSON path", "[asset][cooker][springbone]") {
    const core::Json Gltf = plana::test::ParseJsonText(R"({
            "extensions": {"VRMC_springBone": {"springs": [{"joints": [{"node": "two"}]}]}}
        })");
    const core::Result<cooker::VrmRawSpringBoneData> Extracted = cooker::ExtractVrmSpringBones(Gltf);
    REQUIRE_FALSE(Extracted);
    CHECK(Extracted.error().Code == core::ErrorCode::InvalidData);
    CHECK(Extracted.error().Message.find("springs[0].joints[0].node") != std::string::npos);
}
#endif

TEST_CASE(
    "Cooked VRoid VRM 0.x sample carries normalized spring bone chains and colliders",
    "[asset][cooker][vrm][springbone]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobPool Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = test::GetContentDirectory().string()});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const asset::HumanoidAvatarPtr Avatar =
        Assets.FindOrLoadAvatar("engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
    REQUIRE(Avatar != nullptr);
    const asset::SkeletonLease SkeletonLease =
        Assets.LoadSkeletonSync("engine://models/vroid_sample_a/vroid_sample_a.vrm/skeleton");
    const asset::SkeletonAssetPtr Skeleton = Assets.TryGetSkeleton(SkeletonLease.Get());
    REQUIRE(Skeleton != nullptr);

    const asset::SpringBoneSetDescription& Set = Avatar->SpringBones;
    REQUIRE_FALSE(Set.IsEmpty());
    CHECK(Set.ColliderGroups.size() == 10u);
    CHECK(Set.Colliders.size() == 22u);
    CHECK(Set.Springs.size() >= 10u);
    CHECK(Set.TotalJointCount() >= 30u);

    std::vector<core::Mat4> BindModel;
    asset::ComputeSkeletonBindModelMatrices(*Skeleton, BindModel);

    for (const asset::SpringBoneColliderDescription& Collider : Set.Colliders) {
        INFO("Collider joint: " << Collider.JointName);
        REQUIRE(Collider.JointIndex >= 0);
        CHECK(Skeleton->Joints[static_cast<usize>(Collider.JointIndex)].Name == Collider.JointName);
        CHECK(Collider.Shape == asset::SpringBoneColliderShape::Sphere);
        CHECK(Collider.Radius > 0.0f);
        CHECK(Collider.Radius < 0.5f);
        const core::Vec3 ModelPosition{
            BindModel[static_cast<usize>(Collider.JointIndex)] * core::Vec4{Collider.Offset, 1.0f}
        };
        CHECK(ModelPosition.y > 0.3f);
        CHECK(ModelPosition.y < Avatar->TotalHeightM + 0.2f);
        CHECK(std::abs(ModelPosition.x) < 1.0f);
        CHECK(std::abs(ModelPosition.z) < 0.5f);
    }

    bool AnyColliderGroupReferenced = false;
    for (const asset::SpringBoneSpringDescription& Spring : Set.Springs) {
        INFO("Spring: " << Spring.Name);
        REQUIRE_FALSE(Spring.Joints.empty());
        AnyColliderGroupReferenced = AnyColliderGroupReferenced || !Spring.ColliderGroupIndices.empty();
        for (const u32 GroupIndex : Spring.ColliderGroupIndices) {
            CHECK(GroupIndex < Set.ColliderGroups.size());
        }
        // VRM 0.x leaf bones always get a 7 cm virtual tail.
        CHECK(glm::length(Spring.EndTailLocalOffset) == Catch::Approx(0.07f).margin(1e-4));
        for (usize Index = 0; Index < Spring.Joints.size(); ++Index) {
            const asset::SpringBoneJointDescription& Joint = Spring.Joints[Index];
            REQUIRE(Joint.JointIndex >= 0);
            CHECK(Skeleton->Joints[static_cast<usize>(Joint.JointIndex)].Name == Joint.JointName);
            CHECK(glm::length(Joint.GravityDirection) == Catch::Approx(1.0f).margin(1e-4));
            CHECK(Joint.Stiffness >= 0.0f);
            CHECK(Joint.DragForce >= 0.0f);
            CHECK(Joint.DragForce <= 1.0f);
            if (Index > 0u) {
                CHECK(
                    Skeleton->Joints[static_cast<usize>(Joint.JointIndex)].ParentIndex ==
                    Spring.Joints[Index - 1u].JointIndex
                );
            }
        }
    }
    CHECK(AnyColliderGroupReferenced);

    anim::SpringBoneRig Rig;
    anim::BuildSpringBoneRig(*Skeleton, Set, 4096u, Rig);
    CHECK(Rig.SimJoints.size() == Set.TotalJointCount());
    CHECK(Rig.JointsOverBudget == 0u);
    CHECK(Rig.ChainCount == Set.Springs.size());
    CHECK(Rig.Colliders.size() == Set.Colliders.size());
    CHECK(Rig.Nodes.size() >= Rig.SimJoints.size());

    anim::SpringBoneRig Budgeted;
    anim::BuildSpringBoneRig(*Skeleton, Set, 5u, Budgeted);
    CHECK(Budgeted.SimJoints.size() == 5u);
    CHECK(Budgeted.JointsOverBudget == Set.TotalJointCount() - 5u);

    const asset::HumanoidAvatarPtr Mpfb2Avatar =
        Assets.FindOrLoadAvatar("engine://models/mpfb2_human/mpfb2_human.glb/avatar");
    REQUIRE(Mpfb2Avatar != nullptr);
    CHECK(Mpfb2Avatar->SpringBones.IsEmpty());

    Assets.Shutdown();
    Vfs.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("SpringBone solver preserves bone lengths and converges to rest", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.4f));
    Description.Springs.push_back(MakeRibbonSpring(1.0f, 0.0f, 0.4f, 0.0f));
    SolverHarness Harness(Description);

    REQUIRE(Harness.Rig.RigBuilt);
    CHECK(Harness.Rig.ChainCount == 2u);
    CHECK(Harness.Rig.SimJoints.size() == 5u);  // HairA..C + RibA..B (last joints are tails only)
    CHECK(Harness.Rig.Nodes.size() == 7u);

    for (i32 Tick = 0; Tick < 10; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.State.SimInitialized);
    CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
    CHECK(Harness.State.LastSubsteps == Harness.Tuning.Substeps);

    const core::Vec3* TailBuffer = Harness.State.CurrentTails.data();
    f32 PeakDeviation = 0.0f;
    for (i32 Tick = 0; Tick < 12; ++Tick) {
        Harness.Input.EntityWorldPosition =
            Harness.Input.EntityWorldPosition.Translated(core::Vec3{0.05f, 0.0f, 0.02f});
        Harness.Tick();
        PeakDeviation = std::max(PeakDeviation, Harness.MaxDeviationFromRest());
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);
    }
    CHECK(PeakDeviation > 0.02f);

    for (i32 Tick = 0; Tick < 900; ++Tick) {
        Harness.Tick();
        REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-4f);

    CHECK(Harness.JointPosition(HeadJoint) == Harness.RestPosition(HeadJoint));
    CHECK(Harness.State.CurrentTails.data() == TailBuffer);

    for (usize Index = 0; Index < Harness.Skeleton.Joints.size(); ++Index) {
        const core::Mat4 Expected = Harness.Model[Index] * Harness.Skeleton.Joints[Index].InverseBindMatrix;
        for (i32 Column = 0; Column < 4; ++Column) {
            for (i32 Row = 0; Row < 4; ++Row) {
                CHECK(Harness.Skin[Index][Column][Row] == Expected[Column][Row]);
            }
        }
    }
}

TEST_CASE("SpringBone gravity and deterministic wind field displace chains", "[anim][springbone]") {
    SECTION("Gravity droops a horizontal ribbon") {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeRibbonSpring(0.2f, 1.0f, 0.4f, 0.0f));
        SolverHarness Harness(Description);
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Harness.Tick();
        }
        CHECK(Harness.JointPosition(RibCJoint).y < Harness.RestPosition(RibCJoint).y - 0.05f);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);

        SolverHarness Weightless(Description);
        Weightless.Input.GravityScale = 0.0f;
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Weightless.Tick();
        }
        CHECK(Weightless.MaxDeviationFromRest() < 1e-6f);
    }

    SECTION("Wind pushes a hanging chain downwind") {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(0.3f, 0.0f, 0.4f));
        SolverHarness Harness(Description);
        Harness.Tuning.Wind.Direction = core::Vec3{1.0f, 0.0f, 0.0f};
        Harness.Tuning.Wind.Strength = 1.0f;
        Harness.Tuning.Wind.GustStrength = 0.5f;
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Harness.Tick();
        }
        CHECK(Harness.JointPosition(HairDJoint).x > Harness.RestPosition(HairDJoint).x + 0.03f);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);

        SolverHarness Turned(Description);
        Turned.Tuning = Harness.Tuning;
        Turned.Input.EntityWorldRotation = glm::angleAxis(glm::radians(180.0f), core::Vec3{0.0f, 1.0f, 0.0f});
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Turned.Tick();
        }
        CHECK(Turned.JointPosition(HairDJoint).x < Turned.RestPosition(HairDJoint).x - 0.03f);

        SolverHarness Sheltered(Description);
        Sheltered.Tuning = Harness.Tuning;
        Sheltered.Input.WindScale = 0.0f;
        for (i32 Tick = 0; Tick < 60; ++Tick) {
            Sheltered.Tick();
        }
        CHECK(Sheltered.MaxDeviationFromRest() < 1e-6f);
    }

    SECTION("A headwind blows a chain to the back of the character whichever way it faces") {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(0.3f, 0.0f, 0.4f));
        SolverHarness Harness(Description);
        Harness.Input.Headwind = 1.0f;
        Harness.Input.EntityWorldRotation = glm::angleAxis(glm::radians(90.0f), core::Axis::Up);
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Harness.Tick();
        }
        const core::Vec3 Moved = Harness.JointPosition(HairDJoint) - Harness.RestPosition(HairDJoint);
        CHECK(glm::dot(Moved, core::Axis::Forward) < -0.03f);
        CHECK(std::abs(Moved.x) < 1e-4f);
    }

    SECTION("Wind field is a pure function of simulation time and position") {
        anim::SpringBoneWindParams Wind{};
        Wind.Direction = core::Vec3{2.0f, 0.0f, 0.0f};
        Wind.Strength = 0.5f;
        Wind.GustStrength = 0.25f;
        Wind.GustFrequencyHz = 0.5f;
        Wind.SpatialPhasePerM = 1.0f;

        const core::DVec3 PositionA{10.0, 1.5, -4.0};
        const core::Vec3 Sample1 = anim::EvaluateSpringBoneWind(Wind, 3.25, PositionA);
        const core::Vec3 Sample2 = anim::EvaluateSpringBoneWind(Wind, 3.25, PositionA);
        CHECK(Sample1.x == Sample2.x);
        CHECK(Sample1.y == 0.0f);
        CHECK(Sample1.z == 0.0f);
        CHECK(Sample1.x >= 0.25f - 1e-5f);
        CHECK(Sample1.x <= 0.75f + 1e-5f);
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.75, PositionA).x != Sample1.x);
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.25, core::DVec3{11.0, 1.5, -4.0}).x != Sample1.x);
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.25, core::DVec3{10.0, 9.0, 7.0}).x == Sample1.x);

        Wind.Direction = core::Vec3{0.0f, 0.0f, 0.0f};
        CHECK(glm::length(anim::EvaluateSpringBoneWind(Wind, 3.25, PositionA)) == 0.0f);
    }
}

TEST_CASE("SpringBone wind is calm unless a world's tuning turns it on", "[anim][springbone]") {
    const anim::SpringBoneTuningParams Defaults{};
    for (const f64 SimTimeSec : {0.0, 1.3, 7.9}) {
        const core::Vec3 Force = anim::EvaluateSpringBoneWind(Defaults.Wind, SimTimeSec, core::DVec3{2.0, 1.0, -3.0});
        CHECK(glm::length(Force) == 0.0f);
    }
}

TEST_CASE("SpringBone tails never end inside sphere or capsule colliders", "[anim][springbone][collision]") {
    constexpr f32 HitRadius = 0.02f;
    constexpr f32 ColliderRadius = 0.1f;
    constexpr f32 Tolerance = 1.5e-3f;

    const auto RunScenario = [&](bool UseCapsule, bool WithCollider, f32& OutMinClearance) {
        asset::SpringBoneSetDescription Description{};
        asset::SpringBoneColliderDescription Collider{};
        Collider.JointName = "Root";
        Collider.Radius = ColliderRadius;
        if (UseCapsule) {
            Collider.Shape = asset::SpringBoneColliderShape::Capsule;
            Collider.Offset = core::Vec3{0.1f, 1.32f, -0.3f};
            Collider.Tail = core::Vec3{0.1f, 1.32f, 0.3f};
        } else {
            Collider.Offset = core::Vec3{0.1f, 1.32f, 0.0f};
            Collider.Tail = Collider.Offset;
        }
        Description.Colliders.push_back(Collider);
        Description.ColliderGroups.push_back(
            asset::SpringBoneColliderGroupDescription{.Name = "Body", .ColliderIndices = {0u}}
        );
        asset::SpringBoneSpringDescription Ribbon = MakeRibbonSpring(0.05f, 1.2f, 0.3f, HitRadius);
        if (WithCollider) {
            Ribbon.ColliderGroupIndices.push_back(0u);
        }
        Description.Springs.push_back(std::move(Ribbon));

        SolverHarness Harness(Description);
        Harness.Tuning.Wind.Direction = core::Vec3{0.0f, 0.0f, 1.0f};
        Harness.Tuning.Wind.Strength = 0.15f;
        Harness.Tuning.Wind.GustStrength = 0.3f;
        CHECK(Harness.Rig.Colliders.size() == 1u);

        OutMinClearance = 1.0e9f;
        for (i32 Tick = 0; Tick < 420; ++Tick) {
            const f64 Phase = static_cast<f64>(Tick) * 0.05;
            Harness.Input.EntityWorldPosition =
                core::WorldPosition64{0.08 * std::sin(Phase), 0.0, 0.05 * std::cos(Phase * 1.7)};
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);

            const core::Vec3 PointA{Harness.Model[0] * core::Vec4{Collider.Offset, 1.0f}};
            const core::Vec3 PointB{Harness.Model[0] * core::Vec4{Collider.Tail, 1.0f}};
            for (usize Tail = RibAJoint + 1u; Tail <= RibCJoint; ++Tail) {
                const f32 Clearance =
                    DistanceToSegment(Harness.JointPosition(Tail), PointA, PointB) - (ColliderRadius + HitRadius);
                OutMinClearance = std::min(OutMinClearance, Clearance);
            }
        }
    };

    for (const bool UseCapsule : {false, true}) {
        INFO("Capsule collider: " << UseCapsule);
        f32 FreeClearance = 0.0f;
        RunScenario(UseCapsule, false, FreeClearance);
        CHECK(FreeClearance < -0.03f);

        f32 CollidedClearance = 0.0f;
        RunScenario(UseCapsule, true, CollidedClearance);
        CHECK(CollidedClearance > -Tolerance);
        CHECK(CollidedClearance < 0.01f);
    }
}

TEST_CASE("SpringBone max angle cone and quality counters", "[anim][springbone]") {
    constexpr f32 MaxAngle = 0.35f;
    const auto MaxSwing = [](const SolverHarness& Harness) {
        f32 Worst = 0.0f;
        for (usize Joint = RibAJoint; Joint < RibCJoint; ++Joint) {
            const auto Parent = static_cast<usize>(Harness.Skeleton.Joints[Joint].ParentIndex);
            const core::Vec3 RestUnderParent = glm::normalize(
                core::Vec3{Harness.Model[Parent] * core::Vec4{Harness.LocalPoses[Joint + 1u].Translation, 0.0f}}
            );
            const core::Vec3 Swung = glm::normalize(Harness.JointPosition(Joint + 1u) - Harness.JointPosition(Joint));
            Worst = std::max(Worst, std::acos(std::clamp(glm::dot(RestUnderParent, Swung), -1.0f, 1.0f)));
        }
        return Worst;
    };

    asset::SpringBoneSetDescription Free{};
    Free.Springs.push_back(MakeRibbonSpring(0.05f, 2.0f, 0.4f, 0.0f));
    SolverHarness Unlimited(Free);
    for (i32 Tick = 0; Tick < 240; ++Tick) {
        Unlimited.Tick();
    }
    CHECK(MaxSwing(Unlimited) > MaxAngle + 0.3f);
    CHECK(Unlimited.State.LastAngleClamps == 0u);
    CHECK(Unlimited.State.LastPenetrations == 0u);

    asset::SpringBoneSetDescription Limited = Free;
    for (asset::SpringBoneJointDescription& Joint : Limited.Springs[0].Joints) {
        Joint.MaxAngleRad = MaxAngle;
    }
    SolverHarness Clamped(Limited);
    REQUIRE(Clamped.Rig.SimJoints.size() == 2u);
    CHECK(Clamped.Rig.SimJoints[0].MaxAngleRad == Catch::Approx(MaxAngle));
    f32 PeakSpeed = 0.0f;
    for (i32 Tick = 0; Tick < 240; ++Tick) {
        Clamped.Tick();
        REQUIRE(Clamped.MaxBoneLengthError() < 1e-5f);
        CHECK(MaxSwing(Clamped) <= MaxAngle + 1e-3f);
        PeakSpeed = std::max(PeakSpeed, Clamped.State.LastMaxAngularSpeedRadPerSec);
    }
    CHECK(Clamped.State.LastAngleClamps > 0u);
    CHECK(MaxSwing(Clamped) == Catch::Approx(MaxAngle).margin(2e-3f));
    INFO("Peak angular speed " << PeakSpeed << ", settled " << Clamped.State.LastMaxAngularSpeedRadPerSec);
    CHECK(PeakSpeed > 2.0f);
    CHECK(Clamped.State.LastMaxAngularSpeedRadPerSec < 0.1f * PeakSpeed);

    asset::SpringBoneSetDescription Wide = Free;
    Wide.Springs[0].Joints[0].MaxAngleRad = 4.0f;
    Wide.Springs[0].Joints[1].MaxAngleRad = -1.0f;
    anim::SpringBoneRig WideRig;
    anim::BuildSpringBoneRig(Clamped.Skeleton, Wide, 512u, WideRig);
    REQUIRE(WideRig.SimJoints.size() == 2u);
    CHECK(WideRig.SimJoints[0].MaxAngleRad == 0.0f);
    CHECK(WideRig.SimJoints[1].MaxAngleRad == 0.0f);

    asset::SpringBoneSetDescription Blocked = Free;
    asset::SpringBoneColliderDescription Collider{};
    Collider.JointName = "Root";
    Collider.Radius = 0.1f;
    Collider.Offset = core::Vec3{0.25f, 1.38f, 0.0f};
    Collider.Tail = Collider.Offset;
    Blocked.Colliders.push_back(Collider);
    Blocked.ColliderGroups.push_back(
        asset::SpringBoneColliderGroupDescription{.Name = "Body", .ColliderIndices = {0u}}
    );
    Blocked.Springs[0].ColliderGroupIndices.push_back(0u);
    SolverHarness Pushed(Blocked);
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        Pushed.Tick();
    }
    CHECK(Pushed.State.LastPenetrations > 0u);

    const u32 Clamps = Clamped.State.LastAngleClamps;
    Clamped.Input.DeltaSec = 0.0f;
    Clamped.Tick();
    CHECK(Clamped.State.LastAngleClamps == Clamps);
}

TEST_CASE("SpringBone substeps follow the animated pose through the tick", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.4f));
    for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
        Joint.MaxAngleRad = 0.3f;
    }
    const auto PeakWhip = [&Description](u32 Substeps) {
        SolverHarness Harness(Description);
        Harness.Tuning.Substeps = Substeps;
        Harness.Tuning.AnchorInertiaScale = 1.0f;
        f32 PeakLag = 0.0f;
        f32 PeakSpeed = 0.0f;
        core::Vec3 PreviousTip{0.0f};
        core::Vec3 PreviousRestTip{0.0f};
        for (i32 Tick = 0; Tick < 150; ++Tick) {
            if (Tick < 90) {
                const f32 Yaw = 0.7f * std::sin(static_cast<f32>(Tick) * (4.0f * std::numbers::pi_v<f32> / 60.0f));
                Harness.LocalPoses[HeadJoint].Rotation = glm::angleAxis(Yaw, core::Vec3{0.0f, 1.0f, 0.0f}) *
                    glm::angleAxis(0.4f * Yaw, core::Vec3{1.0f, 0.0f, 0.0f});
            } else {
                Harness.LocalPoses[HeadJoint].Rotation = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            }
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
            PeakLag = std::max(PeakLag, Harness.MaxDeviationFromRest());
            const core::Vec3 Tip = Harness.JointPosition(HairDJoint);
            const core::Vec3 RestTip = Harness.RestPosition(HairDJoint);
            if (Tick > 0) {
                PeakSpeed = std::max(PeakSpeed, glm::length((Tip - PreviousTip) - (RestTip - PreviousRestTip)) * 60.0f);
            }
            PreviousTip = Tip;
            PreviousRestTip = RestTip;
        }
        CHECK(Harness.MaxDeviationFromRest() < 0.01f);
        return std::pair{PeakLag, PeakSpeed};
    };
    const auto [LagOne, SpeedOne] = PeakWhip(1u);
    const auto [LagTwo, SpeedTwo] = PeakWhip(2u);
    const auto [LagFour, SpeedFour] = PeakWhip(4u);
    INFO("peak lag 1/2/4 substeps " << LagOne << " / " << LagTwo << " / " << LagFour);
    INFO("peak relative tip speed 1/2/4 substeps " << SpeedOne << " / " << SpeedTwo << " / " << SpeedFour);
    CHECK(LagOne > 0.05f);
    CHECK(LagTwo == Catch::Approx(LagOne).epsilon(0.25));
    CHECK(LagFour == Catch::Approx(LagOne).epsilon(0.25));
    CHECK(SpeedTwo < 1.25f * SpeedOne);
    CHECK(SpeedFour < 1.25f * SpeedOne);
}

TEST_CASE("SpringBone chains ride their anchor bone by the anchor inertia share", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(0.2f, 0.0f, 0.4f));
    const auto PeakLag = [&Description](f32 TuningScale, f32 EntityScale) {
        SolverHarness Harness(Description);
        REQUIRE(Harness.Rig.AnchorJoints.size() == 1u);
        CHECK(Harness.Rig.AnchorJoints[0] == HeadJoint);
        for (const anim::SpringBoneSimJoint& Joint : Harness.Rig.SimJoints) {
            CHECK(Joint.AnchorIndex == 0);
        }
        Harness.Tuning.AnchorInertiaScale = TuningScale;
        Harness.Input.AnchorInertiaScale = EntityScale;
        f32 Peak = 0.0f;
        for (i32 Tick = 0; Tick < 90; ++Tick) {
            const f32 Yaw = 0.7f * std::sin(static_cast<f32>(Tick) * (4.0f * std::numbers::pi_v<f32> / 60.0f));
            Harness.LocalPoses[HeadJoint].Rotation = glm::angleAxis(Yaw, core::Vec3{0.0f, 1.0f, 0.0f}) *
                glm::angleAxis(0.4f * Yaw, core::Vec3{1.0f, 0.0f, 0.0f});
            Harness.LocalPoses[HeadJoint].Translation.x = 0.05f * Yaw;
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
            Peak = std::max(Peak, Harness.MaxDeviationFromRest());
        }
        return Peak;
    };
    const f32 Full = PeakLag(1.0f, 1.0f);
    const f32 Fifth = PeakLag(0.2f, 1.0f);
    const f32 Riding = PeakLag(0.0f, 1.0f);
    INFO("peak lag at anchor inertia 1 / 0.2 / 0: " << Full << " / " << Fifth << " / " << Riding);
    CHECK(Full > 0.05f);
    CHECK(Fifth < 0.35f * Full);
    CHECK(Fifth > 0.05f * Full);
    CHECK(Riding < 1.0e-3f);
    CHECK(PeakLag(0.4f, 0.5f) == Catch::Approx(Fifth).epsilon(1.0e-4));

    world::World Tunings;
    Tunings.RegisterTuning<anim::SpringBoneTuningParams>();
    REQUIRE(Tunings.PatchTuning("spring_bone", core::Json{{"AnchorInertiaScale", 0.25}}));
    CHECK(Tunings.GetTuning<anim::SpringBoneTuningParams>().AnchorInertiaScale == Catch::Approx(0.25f));
}

TEST_CASE("SpringBone pose pull returns soft chains to the animated pose", "[anim][springbone]") {
    // KawaiiPhysics-style pull: with no VRM stiffness a shoved chain only comes back through PullTowardPose, which
    // moves the tail a fixed share of the way to its animated position each 60 Hz step (rate-independent under
    // substeps).
    const auto ShoveAndSettle = [](f32 PullTowardPose, f32& OutPeak) {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 0.3f));
        for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
            Joint.PullTowardPose = PullTowardPose;
        }
        SolverHarness Harness(Description);
        REQUIRE(Harness.Rig.RigBuilt);
        for (const anim::SpringBoneSimJoint& Joint : Harness.Rig.SimJoints) {
            CHECK(Joint.PullTowardPose == Catch::Approx(PullTowardPose));
        }
        OutPeak = 0.0f;
        for (i32 Tick = 0; Tick < 12; ++Tick) {
            Harness.Input.EntityWorldPosition =
                Harness.Input.EntityWorldPosition.Translated(core::Vec3{0.05f, 0.0f, 0.02f});
            Harness.Tick();
            OutPeak = std::max(OutPeak, Harness.MaxDeviationFromRest());
        }
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
        }
        return Harness.MaxDeviationFromRest();
    };
    f32 FreePeak = 0.0f;
    f32 PulledPeak = 0.0f;
    const f32 Free = ShoveAndSettle(0.0f, FreePeak);
    const f32 Pulled = ShoveAndSettle(0.1f, PulledPeak);
    INFO("settled deviation without / with pose pull: " << Free << " / " << Pulled);
    CHECK(FreePeak > 0.02f);
    CHECK(PulledPeak > 0.02f);  // still swings visibly
    CHECK(Free > 0.01f);  // nothing brings a stiffness-0 chain back
    CHECK(Pulled < 1.0e-3f);

    asset::SpringBoneSetDescription Bad{};
    Bad.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 0.3f));
    Bad.Springs[0].Joints[0].PullTowardPose = 4.0f;
    Bad.Springs[0].Joints[1].PullTowardPose = -1.0f;
    SolverHarness Clamped(Bad);
    CHECK(Clamped.Rig.SimJoints[0].PullTowardPose == 1.0f);
    CHECK(Clamped.Rig.SimJoints[1].PullTowardPose == 0.0f);
}

TEST_CASE("SpringBone linked strands clear a collider together", "[anim][springbone]") {
    // A leg sphere behind the hair's first tail. It pushes a strand up to three times its swing limit, linked or not,
    // and the strand next to the one it touches swings along (MMD's sideways skirt joints).
    const core::Vec3 Center{0.0f, 1.45f, -0.13f};
    constexpr f32 Radius = 0.05f;
    const auto Run = [&](bool Linked, f32 MaxAngleRad, f32& OutDistance, f32& OutNeighborSwing) {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
        Description.Springs.push_back(MakeRibbonSpring(1.0f, 0.0f, 0.5f, 0.0f));
        Description.Springs[0].Joints[0].MaxAngleRad = MaxAngleRad;
        Description.Springs[0].ColliderGroupIndices = {0u};
        Description.ColliderGroups.push_back(
            asset::SpringBoneColliderGroupDescription{.Name = "Leg", .ColliderIndices = {0u}}
        );
        asset::SpringBoneColliderDescription Leg{};
        Leg.JointName = "Root";
        Leg.Offset = Center;
        Leg.Radius = Radius;
        Description.Colliders.push_back(Leg);
        if (Linked) {
            Description.Springs[0].Joints[0].SideJointNames = {"RibA"};
            Description.Springs[1].Joints[0].SideJointNames = {"HairA", "Missing"};
        }
        SolverHarness Harness(Description);
        for (i32 Tick = 0; Tick < 120; ++Tick) {
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
        }
        OutDistance = glm::length(Harness.JointPosition(HairAJoint + 1u) - Center);
        OutNeighborSwing = glm::length(Harness.JointPosition(RibAJoint + 1u) - Harness.RestPosition(RibAJoint + 1u));
        const f32 Swing = glm::length(Harness.JointPosition(HairAJoint + 1u) - Harness.RestPosition(HairAJoint + 1u));
        CHECK(Swing < 0.15f * 3.0f * MaxAngleRad + 1.0e-5f);
    };
    f32 LooseDistance = 0.0f;
    f32 LooseNeighbor = 0.0f;
    f32 LinkedDistance = 0.0f;
    f32 LinkedNeighbor = 0.0f;
    f32 WideDistance = 0.0f;
    f32 WideNeighbor = 0.0f;
    Run(false, 0.02f, LooseDistance, LooseNeighbor);
    Run(true, 0.02f, LinkedDistance, LinkedNeighbor);
    Run(true, 0.2f, WideDistance, WideNeighbor);
    INFO(
        "distance " << LooseDistance << " -> " << LinkedDistance << ", neighbor " << LooseNeighbor << " -> "
                    << LinkedNeighbor
    );
    CHECK(LooseDistance < Radius - 0.005f);
    CHECK(LinkedDistance < Radius - 0.005f);
    CHECK(WideDistance > Radius - 0.001f);
    CHECK(LooseNeighbor < 1.0e-4f);
    CHECK(LinkedNeighbor > 0.002f);
}

TEST_CASE("A leg that moves into the top of a strand does not throw the strand up", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(0.9f, 0.06f, 0.45f));
    Description.Springs[0].ColliderGroupIndices = {0u};
    Description.ColliderGroups.push_back(
        asset::SpringBoneColliderGroupDescription{.Name = "Leg", .ColliderIndices = {0u}}
    );
    asset::SpringBoneColliderDescription Leg{};
    Leg.JointName = "RibA";
    Leg.Radius = 0.07f;
    Description.Colliders.push_back(Leg);

    SolverHarness Harness(Description);
    Harness.LocalPoses[RibAJoint].Translation = core::Vec3{0.02f, 0.07f, -0.07f};
    core::Vec3 LastM{0.0f};
    for (i32 Tick = 0; Tick < 240; ++Tick) {
        Harness.Tick();
        const core::Vec3 HeadM = Harness.JointPosition(HairAJoint);
        const core::Vec3 TailM = Harness.JointPosition(HairAJoint + 1u);
        INFO("tick " << Tick << ", tail " << TailM.x << " " << TailM.y << " " << TailM.z);
        CHECK(TailM.y < HeadM.y);
        if (Tick > 120) {
            CHECK(glm::length(TailM - LastM) < 1e-3f);
        }
        LastM = TailM;
    }
}

TEST_CASE("A strand moves along with a body part that comes closer than in the bind pose", "[anim][springbone]") {
    constexpr f32 Radius = 0.1f;
    constexpr usize HairCJoint = HairAJoint + 2u;
    const auto DistanceToBody = [](f32 BodyFollowFraction) {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
        for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
            Joint.MaxAngleRad = 0.01f;
        }
        Description.Springs[0].ColliderGroupIndices = {0u};
        Description.ColliderGroups.push_back({.Name = "Thigh", .ColliderIndices = {0u}});
        // RibA is not simulated here, so its animated pose moves the sphere.
        const core::Vec3 OffsetM{0.01f, -0.2f, -0.1f};
        Description.Colliders.push_back({.JointName = "RibA", .Offset = OffsetM, .Tail = OffsetM, .Radius = Radius});
        SolverHarness Harness(Description);
        Harness.Tuning.BodyFollowFraction = BodyFollowFraction;
        for (i32 Tick = 0; Tick < 60; ++Tick) {
            Harness.LocalPoses[RibAJoint].Translation.x = 0.1f - 0.001f * static_cast<f32>(Tick);
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
        }
        return glm::distance(Harness.JointPosition(HairCJoint), Harness.JointPosition(RibAJoint) + OffsetM);
    };
    const f32 Left = DistanceToBody(0.0f);
    const f32 Following = DistanceToBody(1.0f);
    INFO("distance " << Left << " -> " << Following);
    CHECK(Left < Radius - 0.02f);
    CHECK(Following > Radius - 0.005f);
}

TEST_CASE("Linked strands stay together when a leg comes close to one of them", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
    Description.Springs.push_back(MakeRibbonSpring(1.0f, 0.0f, 0.5f, 0.0f));
    Description.Springs[0].Joints[0].SideJointNames = {"RibA"};
    Description.Springs[1].Joints[0].SideJointNames = {"HairA"};
    Description.Springs[0].ColliderGroupIndices = {0u};
    Description.ColliderGroups.push_back({.Name = "Leg", .ColliderIndices = {0u}});
    Description.Colliders.push_back({.JointName = "Leg", .Radius = 0.15f});
    SolverHarness Harness(Description);
    const auto PushedM = [&](usize Joint) {
        return Harness.JointPosition(Joint).z - Harness.RestPosition(Joint).z;
    };
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        Harness.LocalPoses[LegJoint].Translation.z = -0.35f + 0.003f * static_cast<f32>(std::min(Tick, 60));
        Harness.Tick();
    }
    const f32 TouchedM = PushedM(HairAJoint + 1u);
    const f32 NeighborM = PushedM(RibAJoint + 1u);
    INFO("touched strand " << TouchedM << " m, its neighbor " << NeighborM << " m");
    CHECK(TouchedM > 0.05f);
    CHECK(NeighborM > 0.6f * TouchedM);
}

TEST_CASE("A leg that moves into the top of a strand does not throw the strand up", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(0.9f, 0.06f, 0.45f));
    Description.Springs[0].ColliderGroupIndices = {0u};
    Description.ColliderGroups.push_back(
        asset::SpringBoneColliderGroupDescription{.Name = "Leg", .ColliderIndices = {0u}}
    );
    asset::SpringBoneColliderDescription Leg{};
    Leg.JointName = "RibA";
    Leg.Radius = 0.07f;
    Description.Colliders.push_back(Leg);

    SolverHarness Harness(Description);
    Harness.LocalPoses[RibAJoint].Translation = core::Vec3{0.02f, 0.07f, -0.07f};
    core::Vec3 LastM{0.0f};
    for (i32 Tick = 0; Tick < 240; ++Tick) {
        Harness.Tick();
        const core::Vec3 HeadM = Harness.JointPosition(HairAJoint);
        const core::Vec3 TailM = Harness.JointPosition(HairAJoint + 1u);
        INFO("tick " << Tick << ", tail " << TailM.x << " " << TailM.y << " " << TailM.z);
        CHECK(TailM.y < HeadM.y);
        if (Tick > 120) {
            CHECK(glm::length(TailM - LastM) < 1e-3f);
        }
        LastM = TailM;
    }
}

TEST_CASE("A strand moves along with a body part that comes closer than in the bind pose", "[anim][springbone]") {
    constexpr f32 Radius = 0.1f;
    constexpr usize HairCJoint = HairAJoint + 2u;
    const auto DistanceToBody = [](f32 BodyFollowFraction) {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
        for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
            Joint.MaxAngleRad = 0.01f;
        }
        Description.Springs[0].ColliderGroupIndices = {0u};
        Description.ColliderGroups.push_back({.Name = "Thigh", .ColliderIndices = {0u}});
        // RibA is not simulated here, so its animated pose moves the sphere.
        const core::Vec3 OffsetM{0.01f, -0.2f, -0.1f};
        Description.Colliders.push_back({.JointName = "RibA", .Offset = OffsetM, .Tail = OffsetM, .Radius = Radius});
        SolverHarness Harness(Description);
        Harness.Tuning.BodyFollowFraction = BodyFollowFraction;
        for (i32 Tick = 0; Tick < 60; ++Tick) {
            Harness.LocalPoses[RibAJoint].Translation.x = 0.1f - 0.001f * static_cast<f32>(Tick);
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
        }
        return glm::distance(Harness.JointPosition(HairCJoint), Harness.JointPosition(RibAJoint) + OffsetM);
    };
    const f32 Left = DistanceToBody(0.0f);
    const f32 Following = DistanceToBody(1.0f);
    INFO("distance " << Left << " -> " << Following);
    CHECK(Left < Radius - 0.02f);
    CHECK(Following > Radius - 0.005f);
}

TEST_CASE("Linked strands stay together when a leg comes close to one of them", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
    Description.Springs.push_back(MakeRibbonSpring(1.0f, 0.0f, 0.5f, 0.0f));
    Description.Springs[0].Joints[0].SideJointNames = {"RibA"};
    Description.Springs[1].Joints[0].SideJointNames = {"HairA"};
    Description.Springs[0].ColliderGroupIndices = {0u};
    Description.ColliderGroups.push_back({.Name = "Leg", .ColliderIndices = {0u}});
    Description.Colliders.push_back({.JointName = "Leg", .Radius = 0.15f});
    SolverHarness Harness(Description);
    const auto PushedM = [&](usize Joint) {
        return Harness.JointPosition(Joint).z - Harness.RestPosition(Joint).z;
    };
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        Harness.LocalPoses[LegJoint].Translation.z = -0.35f + 0.003f * static_cast<f32>(std::min(Tick, 60));
        Harness.Tick();
    }
    const f32 TouchedM = PushedM(HairAJoint + 1u);
    const f32 NeighborM = PushedM(RibAJoint + 1u);
    INFO("touched strand " << TouchedM << " m, its neighbor " << NeighborM << " m");
    CHECK(TouchedM > 0.05f);
    CHECK(NeighborM > 0.6f * TouchedM);
}

TEST_CASE("SpringBone colliders only push out penetration beyond the bind-pose overlap", "[anim][springbone]") {
    // A body sphere already holds the hanging hair's tip in the bind pose (an MMD thigh body around a skirt). The
    // chain must not flip away from it on the first tick, yet the sphere must still push the hair once the body
    // moves further into it.
    asset::SpringBoneSetDescription Description{};
    asset::SpringBoneColliderDescription Body{};
    Body.JointName = "RibA";  // not simulated here, so its animated pose moves the sphere
    Body.Radius = 0.1f;
    Body.Offset = core::Vec3{-0.1f, -0.4f, -0.04f};
    Body.Tail = Body.Offset;
    Description.Colliders.push_back(Body);
    Description.ColliderGroups.push_back(
        asset::SpringBoneColliderGroupDescription{.Name = "Body", .ColliderIndices = {0u}}
    );
    Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
    Description.Springs[0].ColliderGroupIndices.push_back(0u);

    SolverHarness Harness(Description);
    const anim::SpringBoneSimJoint& Last = Harness.Rig.SimJoints.back();
    REQUIRE(Last.ColliderRefCount == 1u);
    CHECK(Harness.Rig.ColliderAllowances[Last.ColliderAllowanceBegin] == Catch::Approx(0.1f - 0.0781f).margin(1e-3));
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-4f);

    Harness.LocalPoses[RibAJoint].Translation.z -= 0.05f;
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        Harness.Tick();
        REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    }
    const f32 Pushed = Harness.MaxDeviationFromRest();
    CHECK(Pushed > 0.01f);
    CHECK(Pushed < 0.1f);
}

TEST_CASE("SpringBone locked rigid chains only move for colliders", "[anim][springbone]") {
    // An all-rigid hair chain (an MMD skirt strip on locked joints) with a body sphere: it becomes one locked rod
    // that holds its animated pose, gets pushed aside when the sphere moves into its tip, and snaps back after.
    asset::SpringBoneSetDescription Description{};
    asset::SpringBoneColliderDescription Body{};
    Body.JointName = "RibA";
    Body.Radius = 0.05f;
    Body.Offset = core::Vec3{-0.1f, -0.35f, -0.25f};  // (0, 1.15, -0.25): 0.15 m behind the hair tip
    Body.Tail = Body.Offset;
    Description.Colliders.push_back(Body);
    Description.ColliderGroups.push_back(
        asset::SpringBoneColliderGroupDescription{.Name = "Body", .ColliderIndices = {0u}}
    );
    Description.Springs.push_back(MakeHairSpring(1.0f, 1.0f, 0.5f));
    Description.Springs[0].ColliderGroupIndices.push_back(0u);
    for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
        Joint.TurnsWithParent = true;
    }
    SolverHarness Harness(Description);
    REQUIRE(Harness.Rig.SimJoints.size() == 1u);
    CHECK(Harness.Rig.SimJoints[0].TurnsAsRod);
    CHECK(Harness.Rig.SimJoints[0].TailPathCount == 3u);
    for (i32 Tick = 0; Tick < 20; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-5f);  // gravity does not move a locked rod

    Harness.LocalPoses[RibAJoint].Translation.z += 0.14f;  // the sphere now holds the tip
    Harness.Tick();
    const core::Vec3 Sphere = Harness.JointPosition(RibAJoint) + core::Vec3{-0.1f, -0.35f, -0.25f};
    CHECK(glm::length(Harness.JointPosition(HairDJoint) - Sphere) > 0.05f - 1e-4f);
    CHECK(Harness.MaxDeviationFromRest() > 0.02f);
    REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);

    Harness.LocalPoses[RibAJoint].Translation.z -= 0.14f;
    Harness.Tick();
    CHECK(Harness.MaxDeviationFromRest() < 1e-5f);
}

TEST_CASE("SpringBone locked rods collide along their length and carry their colliders", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    asset::SpringBoneColliderDescription Body{};
    Body.JointName = "RibA";
    Body.Radius = 0.05f;
    Body.Offset = core::Vec3{-0.1f, -0.125f, -0.2f};  // (0, 1.375, -0.2): 0.1 m behind the middle of the rod
    Body.Tail = Body.Offset;
    asset::SpringBoneColliderDescription HairEnd{};
    HairEnd.JointName = "HairD";
    HairEnd.Radius = 0.02f;
    HairEnd.Offset = core::Vec3{0.4f, 0.35f, 0.1f};  // at the ribbon's tip (0.4, 1.5, 0) in the bind pose
    HairEnd.Tail = HairEnd.Offset;
    Description.Colliders = {Body, HairEnd};
    Description.ColliderGroups.push_back(
        asset::SpringBoneColliderGroupDescription{.Name = "Body", .ColliderIndices = {0u}}
    );
    Description.ColliderGroups.push_back(
        asset::SpringBoneColliderGroupDescription{.Name = "Hair", .ColliderIndices = {1u}}
    );
    Description.Springs.push_back(MakeHairSpring(1.0f, 1.0f, 0.5f));
    Description.Springs[0].ColliderGroupIndices = {0u, 1u};
    for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
        Joint.TurnsWithParent = true;
    }
    asset::SpringBoneSpringDescription Ribbon{};
    Ribbon.Name = "Ribbon";
    Ribbon.Joints = {MakeSpringJoint("RibB", 1.0f, 0.0f, 0.5f, 0.0f), MakeSpringJoint("RibC", 1.0f, 0.0f, 0.5f, 0.0f)};
    Ribbon.ColliderGroupIndices.push_back(1u);
    Description.Springs.push_back(Ribbon);

    SolverHarness Harness(Description);
    REQUIRE(Harness.Rig.SimJoints.size() == 2u);
    const anim::SpringBoneSimJoint& Rod = Harness.Rig.SimJoints[0];
    REQUIRE(Rod.TurnsAsRod);
    REQUIRE(Rod.DrivenColliderCount == 1u);
    CHECK(Harness.Rig.DrivenColliders[Rod.DrivenColliderBegin] == 1u);
    CHECK(Rod.ColliderRefCount == 1u);
    CHECK(Harness.Rig.SimJoints[1].ColliderRefCount == 1u);
    for (i32 Tick = 0; Tick < 10; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-5f);

    Harness.LocalPoses[RibAJoint].Translation.z += 0.08f;  // sphere centre 0.02 m from the middle of the rod
    Harness.Tick();
    const core::Vec3 Sphere = Harness.JointPosition(RibAJoint) + core::Vec3{-0.1f, -0.125f, -0.2f};
    CHECK(
        DistanceToSegment(Sphere, Harness.JointPosition(HairAJoint + 1u), Harness.JointPosition(HairDJoint)) >
        0.05f - 1e-3f
    );
    CHECK(glm::length(Harness.JointPosition(HairDJoint) - Harness.RestPosition(HairDJoint)) > 0.02f);
    REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    const core::Vec3 Carried{Harness.Model[HairDJoint] * core::Vec4{0.4f, 0.35f, 0.1f, 1.0f}};
    CHECK(glm::length(Harness.State.ModelColliders[1].PointA - Carried) < 1e-4f);
    CHECK(
        glm::length(Carried - core::Vec3{Harness.RestModel[HairDJoint] * core::Vec4{0.4f, 0.35f, 0.1f, 1.0f}}) > 0.01f
    );
}

TEST_CASE("SpringBone rigid joints swing with the joint above them", "[anim][springbone]") {
    // HairB and HairC are rigid (MMD joints with no rotation range): HairA aims at HairD, and the three
    // bones stay a straight rod while sideways gravity swings it.
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(0.05f, 0.0f, 0.4f));
    Description.Springs[0].Joints[1].TurnsWithParent = true;
    Description.Springs[0].Joints[2].TurnsWithParent = true;
    for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
        Joint.GravityPower = 2.0f;
        Joint.GravityDirection = core::Vec3{1.0f, 0.0f, 0.0f};
    }
    SolverHarness Harness(Description);
    REQUIRE(Harness.Rig.SimJoints.size() == 1u);
    CHECK(Harness.Rig.SimJoints[0].JointIndex == HairAJoint);
    CHECK(Harness.Rig.SimJoints[0].TailPathCount == 3u);
    CHECK(Harness.Rig.ChainCount == 1u);
    for (i32 Tick = 0; Tick < 120; ++Tick) {
        Harness.Tick();
        REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    }
    CHECK(Harness.JointPosition(HairDJoint).x - Harness.RestPosition(HairDJoint).x > 0.2f);
    const core::Vec3 RodDirection =
        glm::normalize(Harness.JointPosition(HairDJoint) - Harness.JointPosition(HairAJoint + 1u));
    for (usize Joint = HairAJoint + 1u; Joint < HairDJoint; ++Joint) {
        const core::Vec3 BoneDirection =
            glm::normalize(Harness.JointPosition(Joint + 1u) - Harness.JointPosition(Joint));
        CHECK(glm::dot(BoneDirection, RodDirection) > 0.99999f);
    }

    asset::SpringBoneSetDescription AllRigid = Description;
    for (asset::SpringBoneJointDescription& Joint : AllRigid.Springs[0].Joints) {
        Joint.TurnsWithParent = true;
    }
    SolverHarness Frozen(AllRigid);
    CHECK(Frozen.Rig.SimJoints.empty());
    CHECK(Frozen.Rig.ChainCount == 0u);
    Frozen.Tick();
    CHECK(Frozen.MaxDeviationFromRest() < 1e-6f);

    asset::SpringBoneSetDescription VirtualEnd{};
    VirtualEnd.Springs.push_back(MakeHairSpring(0.05f, 2.0f, 0.4f));
    VirtualEnd.Springs[0].Joints[3].TurnsWithParent = true;
    VirtualEnd.Springs[0].EndTailLocalOffset = core::Vec3{0.0f, -0.1f, 0.0f};
    SolverHarness Tailed(VirtualEnd);
    REQUIRE(Tailed.Rig.SimJoints.size() == 3u);
    CHECK(Tailed.Rig.SimJoints[2].TailPathCount == 1u);
    CHECK(Tailed.Rig.SimJoints[2].VirtualTailLocal.y == Catch::Approx(-0.1f));
}

TEST_CASE("SpringBone inertia clamp, teleport reset, and anim LOD catch-up", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 1.0f));

    const auto LateralLagAfterMove = [&](f32 ClampDistanceM, f64 MoveDistanceM) {
        SolverHarness Harness(Description);
        Harness.Tuning.Substeps = 1u;
        Harness.Tuning.InertiaClampSpeedMps = ClampDistanceM / Harness.Input.TickSec;
        Harness.Tick();
        Harness.Input.EntityWorldPosition = core::WorldPosition64{MoveDistanceM, 0.0, 0.0};
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 0u);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);
        return Harness.RestPosition(HairAJoint + 1u).x - Harness.JointPosition(HairAJoint + 1u).x;
    };

    const f32 SmallMoveLag = LateralLagAfterMove(0.25f, 0.01);
    CHECK(SmallMoveLag > 0.008f);
    CHECK(SmallMoveLag <= 0.0101f);

    const f32 ClampedLag = LateralLagAfterMove(0.02f, 0.12);
    const f32 UnclampedLag = LateralLagAfterMove(1.0f, 0.12);
    CHECK(ClampedLag > 0.015f);
    CHECK(ClampedLag <= 0.0201f);
    CHECK(UnclampedLag > 0.08f);

    SECTION("Teleport resets the spring state instead of whipping the chain") {
        SolverHarness Harness(Description);
        Harness.Tick();
        Harness.Input.EntityWorldPosition = core::WorldPosition64{0.05, 0.0, 0.0};
        Harness.Tick();
        CHECK(Harness.MaxDeviationFromRest() > 0.01f);

        Harness.Input.EntityWorldPosition = core::WorldPosition64{500.0, 20.0, -300.0};
        anim::ResetSpringBoneSimulation(Harness.State);
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 1u);
        CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
        CHECK(Harness.State.SimInitialized);

        Harness.Input.EntityWorldPosition = core::WorldPosition64{500.04, 20.0, -300.0};
        Harness.Tick();
        CHECK(Harness.MaxDeviationFromRest() > 0.01f);
        anim::ResetSpringBoneSimulation(Harness.State);
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 2u);
        CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
    }

    SECTION("Sudden turns are clamped per tick") {
        SolverHarness Harness(Description);
        Harness.Tuning.Substeps = 1u;
        Harness.Tuning.InertiaClampTurnRateDegPerSec = 5.0f / Harness.Input.TickSec;
        Harness.Tick();
        Harness.Input.EntityWorldRotation = glm::angleAxis(glm::radians(120.0f), core::Vec3{0.0f, 1.0f, 0.0f});
        Harness.Tick();
        const f32 Lag = glm::length(Harness.JointPosition(HairAJoint + 1u) - Harness.RestPosition(HairAJoint + 1u));
        CHECK(Lag > 0.002f);
        CHECK(Lag < 0.02f);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);
    }

    SECTION("Throttled evaluations catch up with a bounded number of substeps") {
        SolverHarness Harness(Description);
        Harness.Tuning.Substeps = 2u;
        Harness.Tuning.MaxCatchUpTicks = 4u;
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 2u);

        Harness.Input.DeltaSec = 4.0f / 60.0f;  // quarter-rate anim LOD
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 8u);

        Harness.Input.DeltaSec = 30.0f / 60.0f;  // long hitch
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 8u);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);

        Harness.Input.DeltaSec = 1.0f / 60.0f;
        Harness.Input.EntityWorldPosition = core::WorldPosition64{0.04, 0.0, 0.0};
        Harness.Tick();
        const core::Vec3 SwungPosition = Harness.JointPosition(HairDJoint);
        CHECK(Harness.MaxDeviationFromRest() > 0.01f);
        Harness.Input.DeltaSec = 0.0f;
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 0u);
        CHECK(glm::length(Harness.JointPosition(HairDJoint) - SwungPosition) < 1e-6f);
    }
}

TEST_CASE("SpringBone zero-dt evaluations never change later ticks", "[anim][springbone]") {
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(0.2f, 0.5f, 0.1f));

    SolverHarness Plain(Description);
    SolverHarness Captured(Description);
    for (i32 Frame = 0; Frame < 30; ++Frame) {
        const core::WorldPosition64 Position{0.01 * static_cast<f64>(Frame), 0.0, 0.0};
        Plain.Input.EntityWorldPosition = Position;
        Captured.Input.EntityWorldPosition = Position;
        if (Frame % 3 == 0) {
            Captured.Input.DeltaSec = 0.0f;
            Captured.Tick();
            Captured.Input.DeltaSec = 1.0f / 60.0f;
        }
        Plain.Tick();
        Captured.Tick();
        for (usize Index = 0; Index < Plain.Skeleton.Joints.size(); ++Index) {
            INFO("frame " << Frame << " joint " << Index);
            CHECK(glm::length(Plain.JointPosition(Index) - Captured.JointPosition(Index)) == 0.0f);
        }
    }
    CHECK(Plain.MaxDeviationFromRest() > 0.001f);

    const std::vector<core::Mat4> TickModel = Plain.Model;
    Plain.Input.DeltaSec = 0.0f;
    Plain.Tick();
    CHECK(std::memcmp(TickModel.data(), Plain.Model.data(), TickModel.size() * sizeof(core::Mat4)) == 0);

    SolverHarness Early(Description);
    Early.Input.DeltaSec = 0.0f;
    Early.Tick();
    CHECK_FALSE(Early.State.SimInitialized);
}

TEST_CASE(
    "The spring_bone tuning resource takes patches of its fields and refuses bad values",
    "[anim][springbone][tuning]"
) {
    world::World Tunings;
    Tunings.RegisterTuning<anim::SpringBoneTuningParams>();
    const anim::SpringBoneTuningParams Defaults{};
    const auto& Params = Tunings.GetTuning<anim::SpringBoneTuningParams>();
    const u64 InitialRevision = Tunings.GetTuningRevision<anim::SpringBoneTuningParams>();

    REQUIRE(Tunings.PatchTuning(
        "spring_bone",
        core::Json{{"Substeps", 4}, {"Wind.Strength", 0.8}, {"Wind.Direction", {0.0, 0.0, -1.0}}}
    ));
    CHECK(Tunings.GetTuningRevision<anim::SpringBoneTuningParams>() == InitialRevision + 1u);
    CHECK(Params.Substeps == 4u);
    CHECK(Params.Wind.Strength == Catch::Approx(0.8f));
    CHECK(Params.Wind.Direction.z == Catch::Approx(-1.0f));
    CHECK(Params.Wind.GustStrength == Defaults.Wind.GustStrength);
    CHECK(Params.CollisionIterations == Defaults.CollisionIterations);

    const core::Result<void> Refused = Tunings.PatchTuning("spring_bone", core::Json{{"Substeps", "many"}});
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Code == core::ErrorCode::InvalidData);
    CHECK(Refused.error().Message.find("Substeps") != std::string::npos);
    CHECK_FALSE(Tunings.PatchTuning("spring_bone", core::Json{{"Wind.Direction", {1.0, 2.0}}}));
    CHECK_FALSE(Tunings.PatchTuning("spring_bone", core::Json::MakeArray()));
    CHECK(Tunings.GetTuningRevision<anim::SpringBoneTuningParams>() == InitialRevision + 1u);
    CHECK(Params.Substeps == 4u);
    CHECK(Params.Wind.Strength == Catch::Approx(0.8f));

    world::World Copy;
    Copy.RegisterTuning<anim::SpringBoneTuningParams>();
    REQUIRE(Copy.ReplaceTuning("spring_bone", Tunings.TuningToJson("spring_bone", core::FieldFilter::Saved)));
    CHECK(Copy.GetTuning<anim::SpringBoneTuningParams>().Substeps == 4u);
    CHECK(Copy.GetTuning<anim::SpringBoneTuningParams>().Wind.Direction.z == Catch::Approx(-1.0f));

    REQUIRE(Tunings.ReplaceTuning("spring_bone", core::Json::MakeObject()));
    CHECK(Params.Substeps == Defaults.Substeps);
}

TEST_CASE(
    "SpringBone 'spring_bone' tuning domain: Runtime registration, Agent tuning_patch, and Hot Reload",
    "[anim][springbone][tuning][agent][hotreload]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath("plana_springbone_hotreload");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "tuning", Ec);
    const std::filesystem::path ConfigPath = TemporaryContent / "tuning" / "spring_bone.json";

    const auto WriteConfig = [&](const core::Json& Root) {
        std::ofstream Out(ConfigPath, std::ios::binary | std::ios::trunc);
        Out << plana::core::ToCanonicalJsonText(Root) << "\n";
    };
    WriteConfig(core::Json{{"SchemaVersion", 1}, {"Values", {{"Substeps", 3}, {"Wind.Strength", 0.33}}}});

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-springbone-tuning";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    REQUIRE(Engine.Initialize(Config));

    const world::TuningSlot* Domain = Engine.GetWorld().FindTuning("spring_bone");
    REQUIRE(Domain != nullptr);
    CHECK(world::TuningFilePath(*Domain) == "engine://tuning/spring_bone.json");
    CHECK(
        world::SaveTuningFile(
            Engine.GetWorld(),
            "spring_bone",
            Engine.GetVfs(),
            "engine://tuning/spring_bone_saved.json"
        )
    );
    const auto& Params = Engine.GetWorld().GetTuning<anim::SpringBoneTuningParams>();
    const auto Revision = [&Engine] {
        return Engine.GetWorld().GetTuningRevision<anim::SpringBoneTuningParams>();
    };
    CHECK(Params.Substeps == 3u);
    CHECK(Params.Wind.Strength == Catch::Approx(0.33f));

    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const u64 RevisionBeforePatch = Revision();
    const core::Json GoodPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "tuning_patch"},
        {"params", {{"Domain", "spring_bone"}, {"Patch", {{"Wind.GustStrength", 0.6}, {"StiffnessScale", 1.5}}}}},
    });
    REQUIRE(GoodPatch.Contains("result"));
    CHECK(Params.Wind.GustStrength == Catch::Approx(0.6f));
    CHECK(Params.StiffnessScale == Catch::Approx(1.5f));
    CHECK(Params.Substeps == 3u);
    CHECK(Revision() == RevisionBeforePatch + 1u);

    const core::Json BadPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tuning_patch"},
        {"params", {{"Domain", "spring_bone"}, {"Patch", {{"Wind.Strength", "gale"}}}}},
    });
    CHECK(BadPatch.Contains("error"));
    CHECK(Revision() == RevisionBeforePatch + 1u);

    const core::Json GetResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "world_query"},
        {"params", {{"IncludeResources", true}, {"Limit", 0}}},
    });
    REQUIRE(GetResponse.Contains("result"));
    CHECK(
        core::ToCompactJsonText(GetResponse["result"]["Resources"]["spring_bone"]).find("Wind.GustStrength") !=
        std::string::npos
    );

    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetAnimationEngine().Inspect(Engine.GetWorld())["SpringBones"]["TuningRevision"] == Revision());

    const u64 RevisionBeforeReload = Revision();
    WriteConfig(
        core::Json{
            {"SchemaVersion", 1},
            {"Values",
             {{"Enabled", true},
              {"Substeps", 5},
              {"CollisionIterations", 3},
              {"Wind.Strength", 0.91},
              {"Wind.Direction", {0.0, 0.0, 1.0}},
              {"MaxTailSpeedMps", 9.0}}},
        }
    );
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetStats().HotReloadEventsApplied >= 1u);
    CHECK(Revision() > RevisionBeforeReload);
    CHECK(Params.Substeps == 5u);
    CHECK(Params.CollisionIterations == 3u);
    CHECK(Params.Wind.Strength == Catch::Approx(0.91f));
    CHECK(Params.Wind.Direction.z == Catch::Approx(1.0f));
    CHECK(Params.MaxTailSpeedMps == Catch::Approx(9.0f));
    CHECK(Params.StiffnessScale == Catch::Approx(1.5f));

    {
        std::ofstream Out(ConfigPath, std::ios::binary | std::ios::trunc);
        Out << "{ \"SchemaVersion\": 1, \"Values\": { \"Substeps\": \"broken-but-valid-json\" } }\n";
    }
    REQUIRE(Engine.StepFrame());
    CHECK(Params.Substeps == 5u);

    Engine.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
}

TEST_CASE(
    "SpringBoneComponent is opt-in: humanoid showcase pose unchanged unless a scene adds the component",
    "[anim][springbone][scene]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    enum class Variant : u8 {
        SceneAsAuthored,
        ComponentEnabled,
        ComponentDisabled,
    };

    constexpr i32 FrameCount = 90;
    const auto RunVariant = [&](Variant Mode, core::Json& OutAnimationInspect, core::Json& OutEntityInspect) {
        runtime::Runtime Engine;
        REQUIRE(test::StartPlayerInputGame(Engine, MakeHumanoidShowcaseConfig("plana-springbone-optin", 2u)));
        world::World& W = Engine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        REQUIRE(W.TryGet<anim::SpringBoneComponent>(Hero) == nullptr);
        if (Mode != Variant::SceneAsAuthored) {
            auto& Spring = W.AddOrReplace<anim::SpringBoneComponent>(Hero);
            Spring.Enabled = (Mode == Variant::ComponentEnabled);
        }
        for (i32 Frame = 0; Frame < FrameCount; ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        OutAnimationInspect = Engine.GetAnimationEngine().Inspect(Engine.GetWorld());
        OutEntityInspect = Engine.GetAnimationEngine().InspectEntity(W, Hero);
        const u64 Hash = HashSkinningPalettes(Engine);
        Engine.Shutdown();
        return Hash;
    };

    core::Json BaseAnimation;
    core::Json BaseEntity;
    const u64 BaseHash = RunVariant(Variant::SceneAsAuthored, BaseAnimation, BaseEntity);
    CHECK(BaseAnimation["SpringBones"]["LastSimulatedEntities"] == 0u);
    CHECK(BaseAnimation["SpringBones"]["LastSimulatedJoints"] == 0u);
    CHECK(BaseEntity["SpringBones"]["HasComponent"] == false);
    CHECK(BaseEntity["SpringBones"]["Enabled"] == false);
    CHECK(BaseEntity["SpringBones"]["JointCount"] == 0u);
    CHECK(test::ValueOf(BaseEntity["SpringBones"]["AvatarSpringCount"].AsU32()) >= 10u);

    core::Json OnAnimation;
    core::Json OnEntity;
    const u64 OnHash = RunVariant(Variant::ComponentEnabled, OnAnimation, OnEntity);
    CHECK(OnAnimation["SpringBones"]["LastSimulatedEntities"] == 1u);
    CHECK(test::ValueOf(OnAnimation["SpringBones"]["LastSimulatedJoints"].AsU32()) >= 30u);
    CHECK(OnAnimation["SpringBones"]["LastJointsOverBudget"] == 0u);
    CHECK(OnEntity["SpringBones"]["Enabled"] == true);
    CHECK(OnEntity["SpringBones"]["Simulating"] == true);
    CHECK(test::ValueOf(OnEntity["SpringBones"]["ChainCount"].AsU32()) >= 10u);
    CHECK(test::ValueOf(OnEntity["SpringBones"]["JointCount"].AsU32()) >= 30u);
    CHECK(OnEntity["SpringBones"]["ColliderCount"] == 22u);
    CHECK(test::ValueOf(OnEntity["SpringBones"]["LastSubsteps"].AsU32()) >= 1u);
    CHECK(OnEntity["SpringBones"].Contains("TuningRevision"));
    CHECK(OnHash != BaseHash);

    core::Json DisabledAnimation;
    core::Json DisabledEntity;
    const u64 DisabledHash = RunVariant(Variant::ComponentDisabled, DisabledAnimation, DisabledEntity);
    CHECK(DisabledAnimation["SpringBones"]["LastSimulatedEntities"] == 0u);
    CHECK(DisabledEntity["SpringBones"]["HasComponent"] == true);
    CHECK(DisabledEntity["SpringBones"]["Enabled"] == false);
    CHECK(DisabledHash == BaseHash);  // bit-identical palettes to the untouched humanoid showcase scene

    world::World Authoring(0x5B0BULL);
    anim::AnimationEngine::RegisterComponents(Authoring);
    const world::EntityId Entity = Authoring.Spawn("SpringAuthored");
    Authoring.AddOrReplace<world::TransformComponent>(Entity);
    Authoring.AddOrReplace<world::MeshComponent>(Entity);
    Authoring.AddOrReplace<anim::SkinnedMeshComponent>(Entity);  // SpringBone needs a skeletal mesh
    auto& Spring = Authoring.AddOrReplace<anim::SpringBoneComponent>(Entity);
    Spring.WindScale = 1.5f;
    Spring.StiffnessScale = 0.8f;
    Spring.GravityScale = 1.2f;
    Spring.DragScale = 0.9f;
    const core::Json Saved = world::SceneSerializer::ToJson(Authoring);
    REQUIRE(Saved["Entities"].Size() == 1u);
    const core::Json& SpringJson = Saved["Entities"][0]["Components"]["SpringBone"];
    CHECK_FALSE(SpringJson.Contains("Enabled"));  // true is the default, so the file leaves it out
    CHECK(test::ValueOf(SpringJson["WindScale"].AsF32()) == Catch::Approx(1.5f));
    CHECK(test::ValueOf(SpringJson["StiffnessScale"].AsF32()) == Catch::Approx(0.8f));
    CHECK(test::ValueOf(SpringJson["GravityScale"].AsF32()) == Catch::Approx(1.2f));
    CHECK(test::ValueOf(SpringJson["DragScale"].AsF32()) == Catch::Approx(0.9f));

    world::World Reloaded(0x5B0BULL);
    anim::AnimationEngine::RegisterComponents(Reloaded);
    REQUIRE(world::SceneSerializer::FromJson(Reloaded, Saved));
    const world::EntityId ReloadedEntity = Reloaded.FindEntityByName("SpringAuthored");
    REQUIRE(ReloadedEntity.IsValid());
    const auto* ReloadedSpring = Reloaded.TryGet<anim::SpringBoneComponent>(ReloadedEntity);
    REQUIRE(ReloadedSpring != nullptr);
    CHECK(ReloadedSpring->WindScale == Catch::Approx(1.5f));
    CHECK(ReloadedSpring->Enabled);
}

namespace {

world::EntityId SpawnSpringDancer(world::World& W, i32 Index) {
    const world::EntityId Entity = W.Spawn("SpringDancer_" + std::to_string(Index));
    world::TransformComponent Transform{};
    Transform.Position = core::WorldPosition64{12.0 + 3.0 * static_cast<f64>(Index), 0.0, -20.0};
    W.AddOrReplace<world::TransformComponent>(Entity, Transform);
    W.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath =
        core::MeshPath("engine://models/vroid_sample_a/vroid_sample_a.vrm");
    auto& SkeletonMesh = W.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
    SkeletonMesh.SkeletonAssetPath = core::SkeletonPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/skeleton");
    SkeletonMesh.AvatarAssetPath = core::AvatarPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
    auto& Animator = W.AddOrReplace<anim::AnimatorComponent>(Entity);
    W.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph = core::AnimationGraphPath(test::BlendSpaceGraph);
    Animator.StartTimeSec = 0.11f * static_cast<f32>(Index);
    W.AddOrReplace<anim::AnimatorRuntimeComponent>(anim::AnimationWrite, Entity, anim::MakeAnimatorRuntime(&Animator));
    auto& Motion = W.AddOrReplace<anim::LocomotionInputRuntimeComponent>(gameplay::GameplayWrite, Entity);
    Motion.LocalMoveVelocityXzMps = core::Vec2{0.0f, -(1.2f + 0.6f * static_cast<f32>(Index))};  // Forward is -Z.
    Motion.LocomotionSpeedMps = 1.2f + 0.6f * static_cast<f32>(Index);
    auto& Spring = W.AddOrReplace<anim::SpringBoneComponent>(Entity);
    Spring.WindScale = 0.5f + 0.25f * static_cast<f32>(Index);
    Spring.StiffnessScale = 0.6f + 0.1f * static_cast<f32>(Index);
    Spring.GravityScale = 1.0f + 0.2f * static_cast<f32>(Index);
    Spring.DragScale = 0.8f + 0.05f * static_cast<f32>(Index);
    return Entity;
}

[[nodiscard]] platform::InputFrame MakeRunJumpAndSprintInput(usize Tick) {
    platform::InputFrame Frame{};
    Frame.Tick = Tick;
    Frame.DeltaSec = 1.0f / 60.0f;
    if (Tick < 200u) {
        Frame.InjectedMove = core::Vec2{0.75f, 0.85f};
        Frame.LookDelta = core::Vec2{0.35f, 0.0f};
    } else if (Tick < 420u) {
        Frame.InjectedMove = core::Vec2{-0.65f, -0.80f};
        Frame.LookDelta = core::Vec2{-0.5f, 0.0f};
        if (Tick == 260u) {
            Frame.SetKeyDown(platform::KeyCode::Space, true);
        }
    } else if (Tick >= 700u) {
        Frame.InjectedMove = core::Vec2{0.35f, 1.0f};
        Frame.LookDelta = core::Vec2{0.6f, 0.0f};
        Frame.SetKeyDown(platform::KeyCode::LeftShift, true);
    }
    return Frame;
}

void KnockDown(world::World& W, world::EntityId Hero) {
    auto* HeroRagdoll = W.TryGet<physics::RagdollComponent>(Hero);
    REQUIRE(HeroRagdoll != nullptr);
    HeroRagdoll->MinActiveDurationSec = 0.45f;
    HeroRagdoll->SettleRequiredDurationSec = 0.35f;
    HeroRagdoll->GetUpDurationSec = 0.55f;
    W.SendRequest(
        physics::RagdollActivateRequest{.Target = W.MakeRef(Hero), .ImpulseNs = core::Vec3{150.0f, 90.0f, 240.0f}}
    );
}

void MoveDancersInCircles(world::World& W, std::span<const world::EntityId> Dancers, usize Tick) {
    for (usize Index = 0; Index < Dancers.size(); ++Index) {
        auto* Transform = W.TryGet<world::TransformComponent>(Dancers[Index]);
        REQUIRE(Transform != nullptr);
        const f64 Time = static_cast<f64>(Tick) / 60.0;
        const f64 Radius = 1.5 + 0.4 * static_cast<f64>(Index);
        const f64 Angle = Time * (0.9 + 0.35 * static_cast<f64>(Index));
        core::WorldPosition64 Position{
            12.0 + 3.0 * static_cast<f64>(Index) + Radius * std::cos(Angle),
            0.0,
            -20.0 + Radius * std::sin(Angle),
        };
        if (Index == 2u && Tick >= 500u) {
            Position.X += 250.0;  // teleport (state reset path)
        }
        if (Index == 3u && (Tick % 97u) == 0u) {
            Position.Z += 0.6;  // sub-teleport hitch (inertia clamp path)
        }
        auto Placed = *Transform;
        Placed.Position = Position;
        Placed.Rotation = glm::angleAxis(static_cast<f32>(-Angle), core::Axis::Up);
        if (Index == 2u && Tick == 500u) {
            Placed.MarkTeleported();
        }
        W.Set(Dancers[Index], Placed);
        if (Index == 5u) {
            auto* Spring = W.TryGet<anim::SpringBoneComponent>(Dancers[Index]);
            Spring->Enabled = ((Tick / 150u) % 2u) == 0u;  // live toggling
        }
    }
}

void CheckSamePosesAndPlaces(const runtime::Runtime& EngineA, const runtime::Runtime& EngineB) {
    const world::World& WorldA = EngineA.GetWorld();
    const world::World& WorldB = EngineB.GetWorld();
    const std::vector<world::EntityId> EntitiesA = WorldA.GetAliveEntitiesSorted();
    const std::vector<world::EntityId> EntitiesB = WorldB.GetAliveEntitiesSorted();
    REQUIRE(EntitiesA.size() == EntitiesB.size());
    f64 MaxPositionError = 0.0;
    f32 MaxSkinError = 0.0f;
    f32 MaxModelError = 0.0f;
    usize ComparedPalettes = 0;
    for (usize Index = 0; Index < EntitiesA.size(); ++Index) {
        REQUIRE(EntitiesA[Index] == EntitiesB[Index]);
        const auto* TransformA = WorldA.TryGet<world::TransformComponent>(EntitiesA[Index]);
        const auto* TransformB = WorldB.TryGet<world::TransformComponent>(EntitiesB[Index]);
        if (TransformA != nullptr && TransformB != nullptr) {
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.X - TransformB->Position.X));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Y - TransformB->Position.Y));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Z - TransformB->Position.Z));
        }
        const auto SkinA = plana::anim::FindSkinningPalette(EngineA.GetWorld(), EntitiesA[Index]);
        const auto SkinB = plana::anim::FindSkinningPalette(EngineB.GetWorld(), EntitiesB[Index]);
        const auto ModelA = plana::anim::FindModelSpaceMatrices(EngineA.GetWorld(), EntitiesA[Index]);
        const auto ModelB = plana::anim::FindModelSpaceMatrices(EngineB.GetWorld(), EntitiesB[Index]);
        REQUIRE(SkinA.size() == SkinB.size());
        REQUIRE(ModelA.size() == ModelB.size());
        ComparedPalettes += SkinA.empty() ? 0u : 1u;
        for (usize JIndex = 0; JIndex < SkinA.size(); ++JIndex) {
            for (i32 Column = 0; Column < 4; ++Column) {
                for (i32 Row = 0; Row < 4; ++Row) {
                    MaxSkinError =
                        std::max(MaxSkinError, std::abs(SkinA[JIndex][Column][Row] - SkinB[JIndex][Column][Row]));
                    MaxModelError =
                        std::max(MaxModelError, std::abs(ModelA[JIndex][Column][Row] - ModelB[JIndex][Column][Row]));
                    REQUIRE(std::isfinite(SkinA[JIndex][Column][Row]));
                }
            }
        }
    }
    CHECK(ComparedPalettes >= 8u);
    CHECK(MaxPositionError == 0.0);
    CHECK(MaxSkinError == 0.0f);
    CHECK(MaxModelError == 0.0f);
}

}  // namespace

TEST_CASE(
    "A 1000-frame run with spring bones, wind and colliders is the same with one and four worker threads",
    "[anim][springbone][determinism]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    constexpr usize FrameCount = 1000u;
    constexpr i32 ExtraDancers = 7;

    const auto RunScenario = [&](const char* InstanceName,
                                 u32 WorkerThreads,
                                 runtime::Runtime& OutEngine,
                                 std::vector<u64>& OutFrameHashes,
                                 u32& OutMaxSimulatedJoints) {
        REQUIRE(test::StartPlayerInputGame(OutEngine, MakeHumanoidShowcaseConfig(InstanceName, WorkerThreads)));

        REQUIRE(OutEngine.PatchTuning(
            "spring_bone",
            core::Json{
                {"Substeps", 3},
                {"CollisionIterations", 2},
                {"Wind.Direction", {0.7, -0.15, -1.0}},
                {"Wind.Strength", 0.55},
                {"Wind.GustStrength", 0.9},
                {"Wind.GustFrequencyHz", 0.8},
                {"Wind.SpatialPhasePerM", 1.9},
            }
        ));

        world::World& W = OutEngine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        W.AddOrReplace<anim::SpringBoneComponent>(Hero);

        std::vector<world::EntityId> Dancers;
        Dancers.reserve(static_cast<usize>(ExtraDancers));
        for (i32 Index = 0; Index < ExtraDancers; ++Index) {
            Dancers.push_back(SpawnSpringDancer(W, Index));
        }
        OutFrameHashes.clear();
        OutFrameHashes.reserve(FrameCount);
        OutMaxSimulatedJoints = 0;
        for (usize Tick = 0; Tick < FrameCount; ++Tick) {
            if (Tick == 450u) {
                KnockDown(W, Hero);
            }
            MoveDancersInCircles(W, Dancers, Tick);
            OutEngine.GetPlatform().InjectInput(MakeRunJumpAndSprintInput(Tick));
            REQUIRE(OutEngine.StepFrame());
            OutFrameHashes.push_back(HashSkinningPalettes(OutEngine));
            OutMaxSimulatedJoints = std::max(
                OutMaxSimulatedJoints,
                OutEngine.GetAnimationEngine()
                    .Inspect(OutEngine.GetWorld())["SpringBones"]["LastSimulatedJoints"]
                    .AsU32()
                    .value_or(0u)
            );
        }
    };

    runtime::Runtime EngineA;
    runtime::Runtime EngineB;
    std::vector<u64> HashesA;
    std::vector<u64> HashesB;
    u32 MaxJointsA = 0;
    u32 MaxJointsB = 0;
    RunScenario("plana-springbone-det-1T", 1u, EngineA, HashesA, MaxJointsA);
    RunScenario("plana-springbone-det-4T", 4u, EngineB, HashesB, MaxJointsB);

    CHECK(MaxJointsA >= 8u * 30u);
    CHECK(MaxJointsA == MaxJointsB);
    const world::World& WorldA = EngineA.GetWorld();
    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    const core::Json HeroSpring = EngineA.GetAnimationEngine().InspectEntity(WorldA, HeroA)["SpringBones"];
    CHECK(HeroSpring["Simulating"] == true);
    CHECK(test::ValueOf(HeroSpring["ResetCount"].AsU32()) >= 1u);  // ragdoll hand-off
    const core::Json TeleportedSpring =
        EngineA.GetAnimationEngine().InspectEntity(WorldA, WorldA.FindEntityByName("SpringDancer_2"))["SpringBones"];
    CHECK(test::ValueOf(TeleportedSpring["ResetCount"].AsU32()) >= 1u);  // teleport
    CHECK(std::ranges::adjacent_find(HashesA, std::not_equal_to<>()) != HashesA.end());

    REQUIRE(HashesA.size() == FrameCount);
    REQUIRE(HashesB.size() == FrameCount);
    usize MismatchedFrames = 0;
    for (usize Tick = 0; Tick < FrameCount; ++Tick) {
        MismatchedFrames += (HashesA[Tick] != HashesB[Tick]) ? 1u : 0u;
    }
    CHECK(MismatchedFrames == 0u);

    CheckSamePosesAndPlaces(EngineA, EngineB);
    EngineA.Shutdown();
    EngineB.Shutdown();
}
