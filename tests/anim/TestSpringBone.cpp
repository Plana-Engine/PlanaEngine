#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <numbers>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "PlayerInputGameModule.h"
#include "RuntimeWriteKey.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningDomainRegistry.h"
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

// Root -> Head -> { HairA -> HairB -> HairC -> HairD (hanging down -Y), RibA -> RibB -> RibC (along +X) }
constexpr usize HeadJoint = 1;
constexpr usize HairAJoint = 2;
constexpr usize HairDJoint = 5;
constexpr usize RibAJoint = 6;
constexpr usize RibCJoint = 8;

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
    Tuning.Wind.GustAmplitude = 0.0f;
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
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.RandomSeed = 0x504C414E415F4D36ULL;
    Config.DeterministicClock = true;
    Config.WorkerThreads = WorkerThreads;
    Config.EnableHotReload = false;
    Config.GameModule = &test::SharedPlayerInputGameModule();
    return Config;
}

}  // namespace

#if defined(PLANA_HAS_COOKER)
TEST_CASE(
    "SpringBone cooker normalizes VRM 1.0 VRMC_springBone and VRM 0.x secondaryAnimation",
    "[asset][cooker][springbone]"
) {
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
    const std::unordered_map<usize, u32> NodeToJoint{{0u, 0u}, {1u, 1u}, {2u, 2u}, {3u, 3u}, {4u, 4u}, {5u, 5u}};

    SECTION("VRM 1.0 VRMC_springBone") {
        const core::Json Gltf = plana::test::ParseJsonText(R"({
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
        })");

        const core::Result<cooker::VrmRawSpringBoneData> Extracted = cooker::ExtractVrmSpringBones(Gltf);
        REQUIRE(Extracted);
        const cooker::VrmRawSpringBoneData& Raw = *Extracted;
        CHECK_FALSE(Raw.FromVrm0);
        REQUIRE(Raw.Colliders.size() == 3u);
        REQUIRE(Raw.Springs.size() == 1u);
        CHECK(Raw.Springs[0].Joints.size() == 4u);
        CHECK(Raw.Springs[0].CenterNodeIndex == 1);

        const asset::SpringBoneSetDescription Set = cooker::BuildCookedSpringBones(Raw, Skeleton, NodeToJoint, false);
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
        // KawaiiPhysics-style proportional pull toward the animated pose (converter extras).
        CHECK(Spring.Joints[0].PosePull == 0.0f);
        CHECK(Spring.Joints[1].PosePull == Catch::Approx(0.1f));
        // Side neighbors by joint name; nodes outside the skeleton (99) are dropped.
        CHECK(Spring.Joints[0].SideJointNames.empty());
        CHECK(Spring.Joints[1].SideJointNames == std::vector<std::string>{"HairA"});
        CHECK_FALSE(Spring.Joints[1].Rigid);
        CHECK(Spring.Joints[2].Rigid);
        // VRM 1.0 defaults for omitted joint parameters.
        CHECK(Spring.Joints[2].JointName == "HairC");
        CHECK(Spring.Joints[2].Stiffness == Catch::Approx(1.0f));
        CHECK(Spring.Joints[2].DragForce == Catch::Approx(0.5f));
        CHECK(Spring.Joints[2].GravityDirection.y == Catch::Approx(-1.0f));
        // The non-skinned tail node became a virtual tail in HairC's local space.
        CHECK(Spring.EndTailLocalOffset.y == Catch::Approx(-0.1f));

        // The cooker's turn of a +Z-facing model to the engine's forward (-Z) rotates model-space gravity by 180
        // degrees around +Y while joint-local collider offsets stay untouched.
        const asset::SpringBoneSetDescription Flipped =
            cooker::BuildCookedSpringBones(Raw, Skeleton, NodeToJoint, true);
        REQUIRE(Flipped.Springs.size() == 1u);
        CHECK(Flipped.Springs[0].Joints[0].GravityDirection.x == Catch::Approx(-0.6f));
        CHECK(Flipped.Springs[0].Joints[0].GravityDirection.y == Catch::Approx(-0.8f));
        CHECK(Flipped.Colliders[0].Offset.z == Catch::Approx(0.02f));

        // .avatar.json round trip (and joint index resolution by name).
        asset::HumanoidAvatarData Avatar{};
        Avatar.SkeletonLogicalPath = Skeleton.LogicalPath;
        Avatar.SpringBones = Set;
        const std::string JsonText = asset::HumanoidAvatarToJsonText(Avatar);
        const core::Json Parsed = plana::test::ParseJsonText(JsonText);
        REQUIRE(Parsed.Contains("spring_bones"));
        CHECK(Parsed["spring_bones"]["colliders"].Size() == 2u);
        CHECK(Parsed["spring_bones"]["colliders"][1]["shape"] == "capsule");
        CHECK(Parsed["spring_bones"]["springs"][0]["joints"][0]["joint_name"] == "HairA");
        // Unlimited joints keep the older avatar JSON (no "max_angle_rad" key).
        CHECK_FALSE(Parsed["spring_bones"]["springs"][0]["joints"][0].Contains("max_angle_rad"));
        CHECK(
            Parsed["spring_bones"]["springs"][0]["joints"][1]["max_angle_rad"].AsF32().value_or(0.0f) ==
            Catch::Approx(0.5f)
        );
        CHECK_FALSE(Parsed["spring_bones"]["springs"][0]["joints"][0].Contains("pose_pull"));
        CHECK(
            Parsed["spring_bones"]["springs"][0]["joints"][1]["pose_pull"].AsF32().value_or(0.0f) == Catch::Approx(0.1f)
        );
        CHECK_FALSE(Parsed["spring_bones"]["springs"][0]["joints"][1].Contains("rigid"));
        CHECK(Parsed["spring_bones"]["springs"][0]["joints"][2]["rigid"] == true);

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
        CHECK(Reloaded.SpringBones.Springs[0].Joints[1].PosePull == Catch::Approx(0.1f));
        CHECK(Reloaded.SpringBones.Springs[0].Joints[1].SideJointNames == std::vector<std::string>{"HairA"});
        CHECK_FALSE(Reloaded.SpringBones.Springs[0].Joints[1].Rigid);
        CHECK(Reloaded.SpringBones.Springs[0].Joints[2].Rigid);

        // Avatars cooked without spring bones (no "spring_bones" key) still load.
        core::Json LegacyJson = Parsed;
        REQUIRE(LegacyJson.Erase("spring_bones"));
        core::Result<asset::HumanoidAvatarData> LegacyAvatar =
            asset::HumanoidAvatarFromJsonText(core::ToCompactJsonText(LegacyJson), &Skeleton);
        REQUIRE(LegacyAvatar.has_value());
        const asset::HumanoidAvatarData Legacy = std::move(LegacyAvatar).value();
        CHECK(Legacy.SpringBones.IsEmpty());
        CHECK_FALSE(plana::test::ParseJsonText(asset::HumanoidAvatarToJsonText(Legacy)).Contains("spring_bones"));
    }

    SECTION("VRM 0.x secondaryAnimation") {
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
        const asset::SpringBoneSetDescription Set = cooker::BuildCookedSpringBones(Raw, Skeleton, NodeToJoint, false);
        REQUIRE(Set.Colliders.size() == 2u);
        CHECK(Set.Colliders[0].JointName == "Head");
        CHECK(Set.Colliders[0].Offset.z == Catch::Approx(-0.02f));
        REQUIRE(Set.ColliderGroups.size() == 1u);
        CHECK(Set.ColliderGroups[0].ColliderIndices == std::vector<u32>{0u, 1u});

        // Root HairA expands into HairA -> HairB -> HairC plus the HairSide branch chain.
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
            // Leaf bones swing toward a virtual tail 7 cm past the bone.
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
        // HairC hangs straight down from HairB, HairSide extends along +X from HairA.
        CHECK(Set.Springs[0].EndTailLocalOffset.y == Catch::Approx(-0.07f).margin(1e-5));
        CHECK(Set.Springs[1].EndTailLocalOffset.x == Catch::Approx(0.07f).margin(1e-5));
    }

    SECTION("Non-VRM glTF yields no spring data") {
        const core::Result<cooker::VrmRawSpringBoneData> Extracted =
            cooker::ExtractVrmSpringBones(plana::test::ParseJsonText(R"({"nodes": []})"));
        REQUIRE(Extracted);
        const cooker::VrmRawSpringBoneData& Raw = *Extracted;
        CHECK(Raw.IsEmpty());
    }

    SECTION("Raw extraction keeps node 0 and drops out-of-range indices") {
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
        // Collider index 1 and group index 1 equal the counts and are dropped.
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

    SECTION("Wrong types in VRM spring bones fail with the JSON path") {
        const core::Json Gltf = plana::test::ParseJsonText(R"({
            "extensions": {"VRMC_springBone": {"springs": [{"joints": [{"node": "two"}]}]}}
        })");
        const core::Result<cooker::VrmRawSpringBoneData> Extracted = cooker::ExtractVrmSpringBones(Gltf);
        REQUIRE_FALSE(Extracted);
        CHECK(Extracted.error().Code == core::ErrorCode::InvalidData);
        CHECK(Extracted.error().Message.find("springs[0].joints[0].node") != std::string::npos);
    }
}
#endif

TEST_CASE(
    "Cooked VRoid VRM 0.x sample carries normalized spring bone chains and colliders",
    "[asset][cooker][vrm][springbone]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = test::GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const asset::HumanoidAvatarPtr Avatar = Assets.FindOrLoadAvatar("engine://models/vroid_sample_a/avatar");
    REQUIRE(Avatar != nullptr);
    const asset::SkeletonLease SkeletonLease = Assets.LoadSkeletonSync("engine://models/vroid_sample_a/skeleton");
    const asset::SkeletonAssetPtr Skeleton = Assets.GetSkeleton(SkeletonLease);
    REQUIRE(Skeleton != nullptr);

    const asset::SpringBoneSetDescription& Set = Avatar->SpringBones;
    REQUIRE_FALSE(Set.IsEmpty());
    // vroid_sample_a.vrm: 10 collider groups holding 22 sphere colliders, 10 bone groups.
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
        // Body colliders sit inside the normalized (+Y up, feet at Y = 0) character volume.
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

    // Every cooked joint is simulated (virtual tails) and the non-spring avatar stays empty.
    anim::SpringBoneRig Rig;
    anim::BuildSpringBoneRig(*Skeleton, Set, 4096u, Rig);
    CHECK(Rig.SimJoints.size() == Set.TotalJointCount());
    CHECK(Rig.JointsOverBudget == 0u);
    CHECK(Rig.ChainCount == Set.Springs.size());
    CHECK(Rig.Colliders.size() == Set.Colliders.size());
    CHECK(Rig.Nodes.size() >= Rig.SimJoints.size());

    // The per-entity joint budget truncates deterministically.
    anim::SpringBoneRig Budgeted;
    anim::BuildSpringBoneRig(*Skeleton, Set, 5u, Budgeted);
    CHECK(Budgeted.SimJoints.size() == 5u);
    // ...and reports every swinging joint it left out, so a too-small budget never goes unnoticed.
    CHECK(Budgeted.JointsOverBudget == Set.TotalJointCount() - 5u);

    const asset::HumanoidAvatarPtr Mpfb2Avatar = Assets.FindOrLoadAvatar("engine://models/mpfb2_human/avatar");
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

    // No external force, no motion: the solver leaves the animated pose alone.
    for (i32 Tick = 0; Tick < 10; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.State.SimInitialized);
    CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
    CHECK(Harness.State.LastSubsteps == Harness.Tuning.Substeps);

    // Shove the character sideways for a few ticks, then let it settle.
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

    // Non-spring joints are never touched and stepping never reallocates the state buffers.
    CHECK(Harness.JointPosition(HeadJoint) == Harness.RestPosition(HeadJoint));
    CHECK(Harness.State.CurrentTails.data() == TailBuffer);

    // Skinning palette stays consistent with the solved model matrices.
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

        // The per-entity gravity multiplier (SpringBoneComponent.gravity_scale) scales the droop.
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
        Harness.Tuning.Wind.GustAmplitude = 0.5f;
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Harness.Tick();
        }
        CHECK(Harness.JointPosition(HairDJoint).x > Harness.RestPosition(HairDJoint).x + 0.03f);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);

        // Wind is world-space: turning the character 180 degrees pushes it the other way in model space.
        SolverHarness Turned(Description);
        Turned.Tuning = Harness.Tuning;
        Turned.Input.EntityWorldRotation = glm::angleAxis(glm::radians(180.0f), core::Vec3{0.0f, 1.0f, 0.0f});
        for (i32 Tick = 0; Tick < 240; ++Tick) {
            Turned.Tick();
        }
        CHECK(Turned.JointPosition(HairDJoint).x < Turned.RestPosition(HairDJoint).x - 0.03f);

        // SpringBoneComponent.wind_scale == 0 opts a character out of the wind field.
        SolverHarness Sheltered(Description);
        Sheltered.Tuning = Harness.Tuning;
        Sheltered.Input.WindScale = 0.0f;
        for (i32 Tick = 0; Tick < 60; ++Tick) {
            Sheltered.Tick();
        }
        CHECK(Sheltered.MaxDeviationFromRest() < 1e-6f);
    }

    SECTION("Wind field is a pure function of simulation time and position") {
        anim::SpringBoneWindParams Wind{};
        Wind.Direction = core::Vec3{2.0f, 0.0f, 0.0f};
        Wind.Strength = 0.5f;
        Wind.GustAmplitude = 0.25f;
        Wind.GustFrequencyHz = 0.5f;
        Wind.SpatialPhasePerMeter = 1.0f;

        const core::DVec3 PositionA{10.0, 1.5, -4.0};
        const core::Vec3 Sample1 = anim::EvaluateSpringBoneWind(Wind, 3.25, PositionA);
        const core::Vec3 Sample2 = anim::EvaluateSpringBoneWind(Wind, 3.25, PositionA);
        CHECK(Sample1.x == Sample2.x);
        CHECK(Sample1.y == 0.0f);
        CHECK(Sample1.z == 0.0f);
        // Bounded by strength +/- gust amplitude along the normalized direction.
        CHECK(Sample1.x >= 0.25f - 1e-5f);
        CHECK(Sample1.x <= 0.75f + 1e-5f);
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.75, PositionA).x != Sample1.x);
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.25, core::DVec3{11.0, 1.5, -4.0}).x != Sample1.x);
        // Positions on the same wave front (perpendicular to the wind) share the same gust phase.
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.25, core::DVec3{10.0, 9.0, 7.0}).x == Sample1.x);

        Wind.Direction = core::Vec3{0.0f, 0.0f, 0.0f};
        CHECK(glm::length(anim::EvaluateSpringBoneWind(Wind, 3.25, PositionA)) == 0.0f);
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
        Harness.Tuning.Wind.GustAmplitude = 0.3f;
        CHECK(Harness.Rig.Colliders.size() == 1u);

        OutMinClearance = 1.0e9f;
        for (i32 Tick = 0; Tick < 420; ++Tick) {
            // The character sways so the colliders (attached to Root) and the chain keep moving.
            const f64 Phase = static_cast<f64>(Tick) * 0.05;
            Harness.Input.EntityWorldPosition =
                core::WorldPosition64{0.08 * std::sin(Phase), 0.0, 0.05 * std::cos(Phase * 1.7)};
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);

            const core::Vec3 PointA{Harness.Model[0] * core::Vec4{Collider.Offset, 1.0f}};
            const core::Vec3 PointB{Harness.Model[0] * core::Vec4{Collider.Tail, 1.0f}};
            // Tails of the simulated joints RibA / RibB are the solved RibB / RibC joint positions.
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
        // Without the collider group the drooping ribbon sinks deep into the collider volume ...
        CHECK(FreeClearance < -0.03f);

        f32 CollidedClearance = 0.0f;
        RunScenario(UseCapsule, true, CollidedClearance);
        // ... with it, every tail stays outside (hit radius + collider radius) and actually touched it.
        CHECK(CollidedClearance > -Tolerance);
        CHECK(CollidedClearance < 0.01f);
    }
}

TEST_CASE("SpringBone max angle cone and quality counters", "[anim][springbone]") {
    // A horizontal ribbon under strong gravity droops far below its rest direction ...
    constexpr f32 MaxAngle = 0.35f;
    const auto MaxSwing = [](const SolverHarness& Harness) {
        f32 Worst = 0.0f;
        for (usize Joint = RibAJoint; Joint < RibCJoint; ++Joint) {
            // Swing is measured against the animated rest direction under the (already swung) parent.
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

    // ... while a MaxAngleRad limit keeps every tail inside its cone around the rest direction.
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
    // Resting against the stop: clamped every substep, barely moving.
    CHECK(Clamped.State.LastAngleClamps > 0u);
    CHECK(MaxSwing(Clamped) == Catch::Approx(MaxAngle).margin(2e-3f));
    INFO("Peak angular speed " << PeakSpeed << ", settled " << Clamped.State.LastMaxAngularSpeedRadPerSec);
    CHECK(PeakSpeed > 2.0f);
    CHECK(Clamped.State.LastMaxAngularSpeedRadPerSec < 0.1f * PeakSpeed);

    // Limits that cannot bind (>= pi) and negative / non-finite values are stored as unlimited.
    asset::SpringBoneSetDescription Wide = Free;
    Wide.Springs[0].Joints[0].MaxAngleRad = 4.0f;
    Wide.Springs[0].Joints[1].MaxAngleRad = -1.0f;
    anim::SpringBoneRig WideRig;
    anim::BuildSpringBoneRig(Clamped.Skeleton, Wide, 512u, WideRig);
    REQUIRE(WideRig.SimJoints.size() == 2u);
    CHECK(WideRig.SimJoints[0].MaxAngleRad == 0.0f);
    CHECK(WideRig.SimJoints[1].MaxAngleRad == 0.0f);

    // Penetration counter: a collider under the ribbon pushes tails out every substep.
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

    // A zero-dt evaluation leaves the counters of the last committed tick untouched.
    const u32 Clamps = Clamped.State.LastAngleClamps;
    Clamped.Input.DeltaSec = 0.0f;
    Clamped.Tick();
    CHECK(Clamped.State.LastAngleClamps == Clamps);
}

TEST_CASE("SpringBone substeps follow the animated pose through the tick", "[anim][springbone]") {
    // The head shakes, then stops, swinging a hair chain against its angle limits. Substeps must move the joints
    // along the head's path: if the first substep took the whole tick's motion, the tails would get several times
    // the real velocity and the chain would whip harder the more substeps run (3.6x tip speed at 4 substeps).
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.4f));
    for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
        Joint.MaxAngleRad = 0.3f;
    }
    const auto PeakWhip = [&Description](u32 Substeps) {
        SolverHarness Harness(Description);
        Harness.Tuning.Substeps = Substeps;
        // The whole head motion turns into swing, so the chain whips as far as the angle limits allow.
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
            // Tip speed relative to the animated tip, measured tick to tick (independent of the substep size).
            const core::Vec3 Tip = Harness.JointPosition(HairDJoint);
            const core::Vec3 RestTip = Harness.RestPosition(HairDJoint);
            if (Tick > 0) {
                PeakSpeed = std::max(PeakSpeed, glm::length((Tip - PreviousTip) - (RestTip - PreviousRestTip)) * 60.0f);
            }
            PreviousTip = Tip;
            PreviousRestTip = RestTip;
        }
        // Settled: the chain hangs at rest again.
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
    // The head shakes with a hair chain hanging from it (no gravity, so only the head motion swings it). With
    // anchor inertia 0 the chain rides the head rigidly; at 0.2 only a fifth of the head motion is left behind.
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
    // The entity multiplier scales the tuning share.
    CHECK(PeakLag(0.4f, 0.5f) == Catch::Approx(Fifth).epsilon(1.0e-4));

    anim::SpringBoneTuningStore Store;
    REQUIRE(Store.FromJsonText(R"({"inertia": {"anchor_inertia_scale": 0.25}})"));
    CHECK(Store.GetParams().AnchorInertiaScale == Catch::Approx(0.25f));
    REQUIRE(Store.FromJsonText(R"({"inertia": {"anchor_inertia_scale": 3.0}})"));
    CHECK(Store.GetParams().AnchorInertiaScale == Catch::Approx(1.0f));
}

TEST_CASE("SpringBone pose pull returns soft chains to the animated pose", "[anim][springbone]") {
    // KawaiiPhysics-style pull: with no VRM stiffness a shoved chain only comes back through PosePull, which moves
    // the tail a fixed share of the way to its animated position each 60 Hz step (rate-independent under substeps).
    const auto ShoveAndSettle = [](f32 PosePull, f32& OutPeak) {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 0.3f));
        for (asset::SpringBoneJointDescription& Joint : Description.Springs[0].Joints) {
            Joint.PosePull = PosePull;
        }
        SolverHarness Harness(Description);
        REQUIRE(Harness.Rig.RigBuilt);
        for (const anim::SpringBoneSimJoint& Joint : Harness.Rig.SimJoints) {
            CHECK(Joint.PosePull == Catch::Approx(PosePull));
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

    // Rig build clamps out-of-range and non-finite values.
    asset::SpringBoneSetDescription Bad{};
    Bad.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 0.3f));
    Bad.Springs[0].Joints[0].PosePull = 4.0f;
    Bad.Springs[0].Joints[1].PosePull = std::numeric_limits<f32>::quiet_NaN();
    SolverHarness Clamped(Bad);
    CHECK(Clamped.Rig.SimJoints[0].PosePull == 1.0f);
    CHECK(Clamped.Rig.SimJoints[1].PosePull == 0.0f);
}

TEST_CASE("SpringBone linked strands clear a collider together", "[anim][springbone]") {
    // A leg sphere behind the hair's first tail. Linked strands clear it even past their swing limit, and the strand
    // next to the one it touches swings along (MMD's sideways skirt joints).
    const core::Vec3 Center{0.0f, 1.45f, -0.13f};
    constexpr f32 Radius = 0.05f;
    const auto Run = [&](bool Linked, f32& OutDistance, f32& OutNeighborSwing) {
        asset::SpringBoneSetDescription Description{};
        Description.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
        Description.Springs.push_back(MakeRibbonSpring(1.0f, 0.0f, 0.5f, 0.0f));
        Description.Springs[0].Joints[0].MaxAngleRad = 0.02f;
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
    };
    f32 LooseDistance = 0.0f;
    f32 LooseNeighbor = 0.0f;
    f32 LinkedDistance = 0.0f;
    f32 LinkedNeighbor = 0.0f;
    Run(false, LooseDistance, LooseNeighbor);
    Run(true, LinkedDistance, LinkedNeighbor);
    INFO(
        "distance " << LooseDistance << " -> " << LinkedDistance << ", neighbor " << LooseNeighbor << " -> "
                    << LinkedNeighbor
    );
    CHECK(LooseDistance < Radius - 0.005f);
    CHECK(LinkedDistance > Radius - 0.001f);
    CHECK(LooseNeighbor < 1.0e-4f);
    CHECK(LinkedNeighbor > 0.002f);

    anim::SpringBoneTuningStore Store;
    REQUIRE(Store.FromJsonText(R"({"multipliers": {"side_share": 3.0}})"));
    CHECK(Store.GetParams().SideShare == Catch::Approx(1.0f));
}

TEST_CASE("SpringBone colliders only push out penetration beyond the bind-pose overlap", "[anim][springbone]") {
    // A body sphere already holds the hanging hair's tip in the bind pose (an MMD thigh body around a skirt). The
    // chain must not flip away from it on the first tick, yet the sphere must still push the hair once the body
    // moves further into it.
    asset::SpringBoneSetDescription Description{};
    asset::SpringBoneColliderDescription Body{};
    Body.JointName = "RibA";  // not simulated here, so its animated pose moves the sphere
    Body.Radius = 0.1f;
    // Sphere center at (0, 1.1, -0.04); the hair tip rests at (0, 1.15, -0.1), 0.078 m from it.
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

    // The body moves 5 cm toward the hair: the tip is pushed out again, without flipping the chain.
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
        Joint.Rigid = true;
    }
    SolverHarness Harness(Description);
    REQUIRE(Harness.Rig.SimJoints.size() == 1u);
    CHECK(Harness.Rig.SimJoints[0].Locked);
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
    // A locked hair rod hangs from (0, 1.6, -0.1) to (0, 1.15, -0.1). A sphere on RibA moves into the middle of the
    // rod (far from its tip), and a collider on HairD (the rod's end) follows the solved rod.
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
        Joint.Rigid = true;
    }
    asset::SpringBoneSpringDescription Ribbon{};
    Ribbon.Name = "Ribbon";
    Ribbon.Joints = {MakeSpringJoint("RibB", 1.0f, 0.0f, 0.5f, 0.0f), MakeSpringJoint("RibC", 1.0f, 0.0f, 0.5f, 0.0f)};
    Ribbon.ColliderGroupIndices.push_back(1u);
    Description.Springs.push_back(Ribbon);

    SolverHarness Harness(Description);
    REQUIRE(Harness.Rig.SimJoints.size() == 2u);
    const anim::SpringBoneSimJoint& Rod = Harness.Rig.SimJoints[0];
    REQUIRE(Rod.Locked);
    REQUIRE(Rod.DrivenColliderCount == 1u);
    CHECK(Harness.Rig.DrivenColliders[Rod.DrivenColliderBegin] == 1u);
    // A joint collides with a moving collider only once the joint driving it is solved: the rod skips its own one,
    // the ribbon (solved after the rod) keeps it.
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
    // The rod's collider rides the solved rod end, not its animated pose.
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
    Description.Springs[0].Joints[1].Rigid = true;
    Description.Springs[0].Joints[2].Rigid = true;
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
    // Swung far to +X ...
    CHECK(Harness.JointPosition(HairDJoint).x - Harness.RestPosition(HairDJoint).x > 0.2f);
    // ... as one straight rod: every rigid bone keeps its rest angle to the bone above it.
    const core::Vec3 RodDirection =
        glm::normalize(Harness.JointPosition(HairDJoint) - Harness.JointPosition(HairAJoint + 1u));
    for (usize Joint = HairAJoint + 1u; Joint < HairDJoint; ++Joint) {
        const core::Vec3 BoneDirection =
            glm::normalize(Harness.JointPosition(Joint + 1u) - Harness.JointPosition(Joint));
        CHECK(glm::dot(BoneDirection, RodDirection) > 0.99999f);
    }

    // A chain that is rigid all the way down is not simulated at all.
    asset::SpringBoneSetDescription AllRigid = Description;
    for (asset::SpringBoneJointDescription& Joint : AllRigid.Springs[0].Joints) {
        Joint.Rigid = true;
    }
    SolverHarness Frozen(AllRigid);
    CHECK(Frozen.Rig.SimJoints.empty());
    CHECK(Frozen.Rig.ChainCount == 0u);
    Frozen.Tick();
    CHECK(Frozen.MaxDeviationFromRest() < 1e-6f);

    // A rigid run at the end of a chain with a virtual tail: the last swinging joint aims at that tail.
    asset::SpringBoneSetDescription VirtualEnd{};
    VirtualEnd.Springs.push_back(MakeHairSpring(0.05f, 2.0f, 0.4f));
    VirtualEnd.Springs[0].Joints[3].Rigid = true;
    VirtualEnd.Springs[0].EndTailLocalOffset = core::Vec3{0.0f, -0.1f, 0.0f};
    SolverHarness Tailed(VirtualEnd);
    REQUIRE(Tailed.Rig.SimJoints.size() == 3u);
    CHECK(Tailed.Rig.SimJoints[2].TailPathCount == 1u);
    CHECK(Tailed.Rig.SimJoints[2].VirtualTailLocal.y == Catch::Approx(-0.1f));
}

TEST_CASE("SpringBone inertia clamp, teleport reset, and anim LOD catch-up", "[anim][springbone]") {
    // Zero stiffness / gravity and full drag: after one tick the tail is exactly the world-anchored
    // previous tail re-projected onto the bone, which isolates the root-motion inertia handling.
    asset::SpringBoneSetDescription Description{};
    Description.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 1.0f));

    // ClampDistanceM per 1/60 s tick of the harness.
    const auto LateralLagAfterMove = [&](f32 ClampDistanceM, f64 MoveDistanceM) {
        SolverHarness Harness(Description);
        Harness.Tuning.Substeps = 1u;
        Harness.Tuning.InertiaClampSpeedMps = ClampDistanceM / Harness.Input.TickSec;
        Harness.Tick();
        Harness.Input.EntityWorldPosition = core::WorldPosition64{MoveDistanceM, 0.0, 0.0};
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 0u);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);
        // HairB (tail of HairA) lags behind in model space (-X) by at most the clamped distance.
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
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 1u);
        CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
        CHECK(Harness.State.SimInitialized);

        // Explicit reset (ragdoll hand-off path) behaves the same.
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
        // HairA sits 0.1 m behind the head: a 5 degree world-anchored lag moves its tail ~0.9 cm,
        // whereas an unclamped 120 degree snap would move it ~17 cm.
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

        // Zero-dt (paused) evaluation holds the current swing without simulating.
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
    // Offscreen capture and paused frames evaluate the pose with dt = 0. Those evaluations must be
    // read-only, otherwise capturing a frame changes the swing of every following frame.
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

    // Re-evaluating the same pose with dt = 0 (paused frame, capture after the last tick) reproduces
    // the last tick's matrices bit for bit.
    const std::vector<core::Mat4> TickModel = Plain.Model;
    Plain.Input.DeltaSec = 0.0f;
    Plain.Tick();
    CHECK(std::memcmp(TickModel.data(), Plain.Model.data(), TickModel.size() * sizeof(core::Mat4)) == 0);

    // A zero-dt evaluation before the first tick must not initialize the simulation either.
    SolverHarness Early(Description);
    Early.Input.DeltaSec = 0.0f;
    Early.Tick();
    CHECK_FALSE(Early.State.SimInitialized);
}

TEST_CASE("SpringBoneTuningStore load, patch, validation, and shipped config defaults", "[anim][springbone][tuning]") {
    anim::SpringBoneTuningStore Store;
    const anim::SpringBoneTuningParams Defaults{};
    const u64 InitialRevision = Store.GetRevision();

    // The shipped JSON mirrors the built-in defaults (no balance constants hidden in C++).
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = test::GetContentDirectory().string()}));
    REQUIRE(Store.LoadFromFile(Vfs, "engine://config/spring_bone.json"));
    CHECK(Store.GetRevision() == InitialRevision + 1u);
    const anim::SpringBoneTuningParams& Loaded = Store.GetParams();
    CHECK(Loaded.Enabled == Defaults.Enabled);
    CHECK(Loaded.Substeps == Defaults.Substeps);
    CHECK(Loaded.MaxCatchUpTicks == Defaults.MaxCatchUpTicks);
    CHECK(Loaded.CollisionIterations == Defaults.CollisionIterations);
    CHECK(Loaded.MaxJointsPerEntity == Defaults.MaxJointsPerEntity);
    CHECK(Loaded.ReferenceRateHz == Defaults.ReferenceRateHz);
    CHECK(Loaded.StiffnessScale == Defaults.StiffnessScale);
    CHECK(Loaded.GravityScale == Defaults.GravityScale);
    CHECK(Loaded.DragScale == Defaults.DragScale);
    CHECK(Loaded.HitRadiusScale == Defaults.HitRadiusScale);
    CHECK(Loaded.InertiaClampSpeedMps == Defaults.InertiaClampSpeedMps);
    CHECK(Loaded.InertiaClampTurnRateDegPerSec == Defaults.InertiaClampTurnRateDegPerSec);
    CHECK(Loaded.TeleportResetSpeedMps == Defaults.TeleportResetSpeedMps);
    CHECK(Loaded.MaxTailSpeedMps == Defaults.MaxTailSpeedMps);
    CHECK(Loaded.Wind.Direction == Defaults.Wind.Direction);
    CHECK(Loaded.Wind.Strength == Defaults.Wind.Strength);
    CHECK(Loaded.Wind.GustAmplitude == Defaults.Wind.GustAmplitude);
    CHECK(Loaded.Wind.GustFrequencyHz == Defaults.Wind.GustFrequencyHz);
    CHECK(Loaded.Wind.SpatialPhasePerMeter == Defaults.Wind.SpatialPhasePerMeter);
    Vfs.Shutdown();

    // Merge-patch keeps untouched fields.
    REQUIRE(Store.PatchFromJson(
        core::Json{{"solver", {{"substeps", 4}}}, {"wind", {{"strength", 0.8}, {"direction", {0.0, 0.0, -1.0}}}}}
    ));
    CHECK(Store.GetRevision() == InitialRevision + 2u);
    CHECK(Store.GetParams().Substeps == 4u);
    CHECK(Store.GetParams().Wind.Strength == Catch::Approx(0.8f));
    CHECK(Store.GetParams().Wind.Direction.z == Catch::Approx(-1.0f));
    CHECK(Store.GetParams().Wind.GustAmplitude == Defaults.Wind.GustAmplitude);
    CHECK(Store.GetParams().CollisionIterations == Defaults.CollisionIterations);

    // Invalid patches are rejected atomically.
    const core::Result<void> Refused = Store.PatchFromJson(core::Json{{"solver", {{"substeps", "many"}}}});
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Code == core::ErrorCode::InvalidData);
    CHECK(Refused.error().Message.find("solver.substeps") != std::string::npos);
    CHECK_FALSE(Store.PatchFromJson(core::Json{{"wind", {{"direction", {1.0, 2.0}}}}}));
    CHECK_FALSE(Store.PatchFromJson(core::Json{{"inertia", 3}}));
    CHECK_FALSE(Store.PatchFromJson(core::Json::MakeArray()));
    CHECK(Store.GetRevision() == InitialRevision + 2u);
    CHECK(Store.GetParams().Substeps == 4u);

    // Out-of-range values are clamped to safe solver limits.
    REQUIRE(Store.PatchFromJson(core::Json{{"solver", {{"substeps", 999}, {"collision_iterations", -3}}}}));
    CHECK(Store.GetParams().Substeps == 8u);
    CHECK(Store.GetParams().CollisionIterations == 0u);

    // Inspect() -> FromJsonText() round trip.
    const core::Json Inspected = Store.Inspect();
    CHECK(Inspected["revision"] == Store.GetRevision());
    CHECK(Inspected["wind"]["strength"].AsF32().value_or(0.0f) == Catch::Approx(0.8f));
    anim::SpringBoneTuningStore Copy;
    REQUIRE(Copy.FromJsonText(core::ToCompactJsonText(Inspected)));
    CHECK(Copy.GetParams().Substeps == 8u);
    CHECK(Copy.GetParams().Wind.Direction.z == Catch::Approx(-1.0f));
    CHECK_FALSE(Copy.FromJsonText("[1, 2, 3]"));
    CHECK_FALSE(Copy.FromJsonText("{ not json"));

    Store.ResetDefaults();
    CHECK(Store.GetParams().Substeps == Defaults.Substeps);
}

TEST_CASE(
    "SpringBone 'spring_bone' tuning domain: Runtime registration, Agent tuning_patch, and Hot Reload",
    "[anim][springbone][tuning][agent][hotreload]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath("plana_springbone_hotreload");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "config", Ec);
    const std::filesystem::path ConfigPath = TemporaryContent / "config" / "spring_bone.json";

    const auto WriteConfig = [&](const core::Json& Root) {
        std::ofstream Out(ConfigPath, std::ios::binary | std::ios::trunc);
        Out << plana::core::ToCanonicalJsonText(Root) << "\n";
    };
    WriteConfig(core::Json{{"schema_version", 1}, {"solver", {{"substeps", 3}}}, {"wind", {{"strength", 0.33}}}});

    runtime::Runtime Engine;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-springbone-tuning";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    REQUIRE(Engine.Initialize(Config));

    // 1. Domain registered and the declarative config was loaded at startup.
    REQUIRE(Engine.GetTuningDomainRegistry().HasDomain("spring_bone"));
    const world::TuningDomainEntry* Domain = Engine.GetTuningDomainRegistry().Find("spring_bone");
    REQUIRE(Domain != nullptr);
    CHECK(Domain->ConfigPath == "engine://config/spring_bone.json");
    REQUIRE(Domain->SaveToFileFunction);
    CHECK(Domain->SaveToFileFunction(Engine.GetVfs(), "engine://config/spring_bone_saved.json"));
    const anim::SpringBoneTuningStore& Store = Engine.GetAnimationEngine().GetSpringBoneTuning();
    CHECK(Store.GetParams().Substeps == 3u);
    CHECK(Store.GetParams().Wind.Strength == Catch::Approx(0.33f));

    // 2. Agent JSON-RPC tuning_patch / subsystem_inspect tuning go through the TuningDomainRegistry.
    agent::AgentDispatcher Dispatcher(Engine);
    const u64 RevisionBeforePatch = Store.GetRevision();
    const core::Json GoodPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "tuning_patch"},
        {"params",
         {{"domain", "spring_bone"},
          {"patch", {{"wind", {{"gust_amplitude", 0.6}}}, {"multipliers", {{"stiffness", 1.5}}}}}}},
    });
    REQUIRE(GoodPatch.Contains("result"));
    CHECK(Store.GetParams().Wind.GustAmplitude == Catch::Approx(0.6f));
    CHECK(Store.GetParams().StiffnessScale == Catch::Approx(1.5f));
    CHECK(Store.GetParams().Substeps == 3u);
    CHECK(Store.GetRevision() == RevisionBeforePatch + 1u);

    const core::Json BadPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tuning_patch"},
        {"params", {{"domain", "spring_bone"}, {"patch", {{"wind", {{"strength", "gale"}}}}}}},
    });
    CHECK(BadPatch.Contains("error"));
    CHECK(Store.GetRevision() == RevisionBeforePatch + 1u);

    const core::Json GetResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "subsystem_inspect"},
        {"params", {{"subsystem", "tuning"}}},
    });
    REQUIRE(GetResponse.Contains("result"));
    CHECK(core::ToCompactJsonText(GetResponse["result"]["spring_bone"]).find("gust_amplitude") != std::string::npos);

    CHECK(Engine.GetAnimationEngine().Inspect()["spring_bones"]["tuning_revision"] == Store.GetRevision());

    // 3. Editing the file on disk is applied without restart.
    const u64 RevisionBeforeReload = Store.GetRevision();
    WriteConfig(
        core::Json{
            {"schema_version", 1},
            {"enabled", true},
            {"solver", {{"substeps", 5}, {"collision_iterations", 3}}},
            {"wind", {{"strength", 0.91}, {"direction", {0.0, 0.0, 1.0}}}},
            {"inertia", {{"teleport_reset_speed_mps", 450.0}}},
        }
    );
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetStats().HotReloadEventsApplied >= 1u);
    CHECK(Store.GetRevision() > RevisionBeforeReload);
    CHECK(Store.GetParams().Substeps == 5u);
    CHECK(Store.GetParams().CollisionIterations == 3u);
    CHECK(Store.GetParams().Wind.Strength == Catch::Approx(0.91f));
    CHECK(Store.GetParams().Wind.Direction.z == Catch::Approx(1.0f));
    CHECK(Store.GetParams().TeleportResetSpeedMps == Catch::Approx(450.0f));
    // A full file reload replaces the previous live patch (stiffness multiplier back to default).
    CHECK(Store.GetParams().StiffnessScale == Catch::Approx(1.0f));

    // A malformed edit is ignored and the last good values stay live.
    {
        std::ofstream Out(ConfigPath, std::ios::binary | std::ios::trunc);
        Out << "{ \"solver\": { \"substeps\": \"broken-but-valid-json\" } }\n";
    }
    REQUIRE(Engine.StepFrame());
    CHECK(Store.GetParams().Substeps == 5u);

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
        REQUIRE(Engine.Initialize(MakeHumanoidShowcaseConfig("plana-springbone-optin", 2u)));
        world::World& W = Engine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        // The committed humanoid showcase scene must not opt in on its own.
        REQUIRE(W.TryGet<anim::SpringBoneComponent>(Hero) == nullptr);
        if (Mode != Variant::SceneAsAuthored) {
            auto& Spring = W.AddOrReplace<anim::SpringBoneComponent>(Hero);
            Spring.Enabled = (Mode == Variant::ComponentEnabled);
        }
        for (i32 Frame = 0; Frame < FrameCount; ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        OutAnimationInspect = Engine.GetAnimationEngine().Inspect();
        OutEntityInspect = Engine.GetAnimationEngine().InspectEntity(W, Hero);
        const u64 Hash = HashSkinningPalettes(Engine);
        Engine.Shutdown();
        return Hash;
    };

    core::Json BaseAnimation;
    core::Json BaseEntity;
    const u64 BaseHash = RunVariant(Variant::SceneAsAuthored, BaseAnimation, BaseEntity);
    CHECK(BaseAnimation["spring_bones"]["last_simulated_entities"] == 0u);
    CHECK(BaseAnimation["spring_bones"]["last_simulated_joints"] == 0u);
    CHECK(BaseEntity["spring_bones"]["has_component"] == false);
    CHECK(BaseEntity["spring_bones"]["enabled"] == false);
    CHECK(BaseEntity["spring_bones"]["joint_count"] == 0u);
    CHECK(BaseEntity["spring_bones"]["avatar_spring_count"].AsU32().value_or(0) >= 10u);

    core::Json OnAnimation;
    core::Json OnEntity;
    const u64 OnHash = RunVariant(Variant::ComponentEnabled, OnAnimation, OnEntity);
    CHECK(OnAnimation["spring_bones"]["last_simulated_entities"] == 1u);
    CHECK(OnAnimation["spring_bones"]["last_simulated_joints"].AsU32().value_or(0) >= 30u);
    CHECK(OnAnimation["spring_bones"]["last_joints_over_budget"] == 0u);
    CHECK(OnEntity["spring_bones"]["enabled"] == true);
    CHECK(OnEntity["spring_bones"]["simulating"] == true);
    CHECK(OnEntity["spring_bones"]["chain_count"].AsU32().value_or(0) >= 10u);
    CHECK(OnEntity["spring_bones"]["joint_count"].AsU32().value_or(0) >= 30u);
    CHECK(OnEntity["spring_bones"]["collider_count"] == 22u);
    CHECK(OnEntity["spring_bones"]["last_substeps"].AsU32().value_or(0) >= 1u);
    CHECK(OnEntity["spring_bones"].Contains("tuning_revision"));
    CHECK(OnHash != BaseHash);  // hair / cloth actually moved (default wind + gravity)

    core::Json DisabledAnimation;
    core::Json DisabledEntity;
    const u64 DisabledHash = RunVariant(Variant::ComponentDisabled, DisabledAnimation, DisabledEntity);
    CHECK(DisabledAnimation["spring_bones"]["last_simulated_entities"] == 0u);
    CHECK(DisabledEntity["spring_bones"]["has_component"] == true);
    CHECK(DisabledEntity["spring_bones"]["enabled"] == false);
    CHECK(DisabledHash == BaseHash);  // bit-identical palettes to the untouched humanoid showcase scene

    // Scene opt-in JSON shape (what a .scene.json entity must carry).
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
    REQUIRE(Saved["entities"].Size() == 1u);
    const core::Json& SpringJson = Saved["entities"][0]["components"]["SpringBone"];
    CHECK(SpringJson["enabled"] == true);
    CHECK(SpringJson["wind_scale"].AsF32().value_or(0.0f) == Catch::Approx(1.5f));
    CHECK(SpringJson["stiffness_scale"].AsF32().value_or(0.0f) == Catch::Approx(0.8f));
    CHECK(SpringJson["gravity_scale"].AsF32().value_or(0.0f) == Catch::Approx(1.2f));
    CHECK(SpringJson["drag_scale"].AsF32().value_or(0.0f) == Catch::Approx(0.9f));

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

TEST_CASE(
    "1000-frame multithreaded headless deterministic SpringBone + wind + collider replay "
    "(0.0 error)",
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
        REQUIRE(OutEngine.Initialize(MakeHumanoidShowcaseConfig(InstanceName, WorkerThreads)));

        // Gusty cross wind so every chain keeps moving and pressing against its body colliders.
        REQUIRE(OutEngine.GetAnimationEngine().GetSpringBoneTuning().PatchFromJson(
            core::Json{
                {"solver", {{"substeps", 3}, {"collision_iterations", 2}}},
                {"wind",
                 {{"direction", {0.7, -0.15, -1.0}},
                  {"strength", 0.55},
                  {"gust_amplitude", 0.9},
                  {"gust_frequency_hz", 0.8},
                  {"spatial_phase_per_m", 1.9}}},
            }
        ));

        physics::RagdollTuningStore& RagdollStore = OutEngine.GetPhysicsWorld().GetRagdollTuning();
        physics::RagdollTuningParams DeterministicHeroProfile = RagdollStore.GetProfile("default"_id);
        DeterministicHeroProfile.MinActiveDurationSec = 0.45f;
        DeterministicHeroProfile.SettleRequiredDurationSec = 0.35f;
        DeterministicHeroProfile.GetUpDurationSec = 0.55f;
        RagdollStore.SetProfile("det_hero"_id, DeterministicHeroProfile);

        world::World& W = OutEngine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        W.AddOrReplace<anim::SpringBoneComponent>(Hero);

        // Extra VRoid characters (>= 4 anim work items => JobSystem::ParallelFor path) on scripted
        // kinematic circling / spinning paths with per-entity SpringBone multipliers.
        std::vector<world::EntityId> Dancers;
        for (i32 Index = 0; Index < ExtraDancers; ++Index) {
            const world::EntityId Entity = W.Spawn("SpringDancer_" + std::to_string(Index));
            auto& Transform = W.AddOrReplace<world::TransformComponent>(Entity);
            Transform.Position = core::WorldPosition64{12.0 + 3.0 * static_cast<f64>(Index), 0.0, -20.0};
            W.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath = "engine://models/vroid_sample_a";
            auto& SkeletonMesh = W.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
            SkeletonMesh.SkeletonAssetPath = "engine://models/vroid_sample_a/skeleton";
            SkeletonMesh.AvatarAssetPath = "engine://models/vroid_sample_a/avatar";
            auto& Animator = W.AddOrReplace<anim::AnimatorComponent>(Entity);
            W.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Profile = "default";
            Animator.StartTimeSec = 0.11f * static_cast<f32>(Index);
            W.AddOrReplace<anim::AnimatorRuntimeComponent>(
                anim::AnimationWrite,
                Entity,
                anim::MakeAnimatorRuntime(&Animator)
            );
            auto& Motion = W.AddOrReplace<anim::LocomotionInputRuntimeComponent>(runtime::RuntimeWrite, Entity);
            Motion.LocalMoveVelocityMps = core::Vec2{0.0f, -(1.2f + 0.6f * static_cast<f32>(Index))};  // Forward is -Z.
            Motion.LocomotionSpeedMps = 1.2f + 0.6f * static_cast<f32>(Index);
            auto& Spring = W.AddOrReplace<anim::SpringBoneComponent>(Entity);
            Spring.WindScale = 0.5f + 0.25f * static_cast<f32>(Index);
            Spring.StiffnessScale = 0.6f + 0.1f * static_cast<f32>(Index);
            Spring.GravityScale = 1.0f + 0.2f * static_cast<f32>(Index);
            Spring.DragScale = 0.8f + 0.05f * static_cast<f32>(Index);
            Dancers.push_back(Entity);
        }

        OutFrameHashes.clear();
        OutFrameHashes.reserve(FrameCount);
        OutMaxSimulatedJoints = 0;
        for (usize Tick = 0; Tick < FrameCount; ++Tick) {
            // Player character: run, strafe, turn, jump, sprint (drives CharacterController + animgraph).
            platform::InputFrame Frame{};
            Frame.Tick = Tick;
            Frame.DeltaSec = 1.0f / 60.0f;
            if (Tick < 200u) {
                Frame.MoveAxis = core::Vec2{0.75f, 0.85f};
                Frame.LookDelta = core::Vec2{0.35f, 0.0f};
            } else if (Tick < 420u) {
                Frame.MoveAxis = core::Vec2{-0.65f, -0.80f};
                Frame.LookDelta = core::Vec2{-0.5f, 0.0f};
                if (Tick == 260u) {
                    Frame.SetKeyDown(platform::KeyCode::Space, true);
                }
            } else if (Tick >= 700u) {
                Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
                Frame.LookDelta = core::Vec2{0.6f, 0.0f};
                Frame.SetKeyDown(platform::KeyCode::LeftShift, true);
            }

            if (Tick == 450u) {
                // Ragdoll hand-off: spring state must reset and resume deterministically after get-up.
                auto* HeroRagdoll = W.TryGet<physics::RagdollComponent>(Hero);
                REQUIRE(HeroRagdoll != nullptr);
                HeroRagdoll->TuningProfile = "det_hero"_id;
                W.SendRequest(
                    physics::RagdollActivateRequest{
                        .Target = W.MakeRef(Hero),
                        .ImpulseNs = core::Vec3{150.0f, 90.0f, 240.0f}
                    }
                );
            }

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
                Transform->Position = Position;
                Transform->Rotation = glm::angleAxis(static_cast<f32>(-Angle), core::Vec3{0.0f, 1.0f, 0.0f});
                if (Index == 5u) {
                    auto* Spring = W.TryGet<anim::SpringBoneComponent>(Dancers[Index]);
                    Spring->Enabled = ((Tick / 150u) % 2u) == 0u;  // live toggling
                }
            }

            OutEngine.GetPlatform().InjectInput(Frame);
            REQUIRE(OutEngine.StepFrame());
            OutFrameHashes.push_back(HashSkinningPalettes(OutEngine));
            OutMaxSimulatedJoints = std::max(
                OutMaxSimulatedJoints,
                OutEngine.GetAnimationEngine().Inspect()["spring_bones"]["last_simulated_joints"].AsU32().value_or(0u)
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

    // The scenario really exercised the solver: 8 simulated characters, resets, and moving hair.
    CHECK(MaxJointsA >= 8u * 30u);
    CHECK(MaxJointsA == MaxJointsB);
    const world::World& WorldA = EngineA.GetWorld();
    const world::World& WorldB = EngineB.GetWorld();
    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    const core::Json HeroSpring = EngineA.GetAnimationEngine().InspectEntity(WorldA, HeroA)["spring_bones"];
    CHECK(HeroSpring["simulating"] == true);
    CHECK(HeroSpring["reset_count"].AsU32().value_or(0) >= 1u);  // ragdoll hand-off
    const core::Json TeleportedSpring =
        EngineA.GetAnimationEngine().InspectEntity(WorldA, WorldA.FindEntityByName("SpringDancer_2"))["spring_bones"];
    CHECK(TeleportedSpring["reset_count"].AsU32().value_or(0) >= 1u);  // teleport
    CHECK(std::ranges::adjacent_find(HashesA, std::not_equal_to<>()) != HashesA.end());

    // Per-frame palette hashes are identical for all 1,000 frames ...
    REQUIRE(HashesA.size() == FrameCount);
    REQUIRE(HashesB.size() == FrameCount);
    usize MismatchedFrames = 0;
    for (usize Tick = 0; Tick < FrameCount; ++Tick) {
        MismatchedFrames += (HashesA[Tick] != HashesB[Tick]) ? 1u : 0u;
    }
    CHECK(MismatchedFrames == 0u);

    // ... and the final state matches with exactly 0.0 error.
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

    EngineA.Shutdown();
    EngineB.Shutdown();
}
