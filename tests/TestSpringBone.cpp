#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <limits>
#include <nlohmann/json.hpp>
#include <numbers>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "TestTempPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimComponents.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/SpringBoneCooker.h"
#endif

namespace {

using namespace plana;

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

void AddJoint(asset::SkeletonAssetData& Skeleton, const char* Name, i32 Parent, const core::Vec3& Translation) {
    asset::SkeletonJointDesc Joint{};
    Joint.Name = Name;
    Joint.ParentIndex = Parent;
    Joint.BindTranslation = Translation;
    Skeleton.Joints.push_back(std::move(Joint));
}

void FinalizeInverseBinds(asset::SkeletonAssetData& Skeleton) {
    std::vector<core::Mat4> BindModel;
    asset::ComputeSkeletonBindModelMatrices(Skeleton, BindModel);
    for (usize Idx = 0; Idx < Skeleton.Joints.size(); ++Idx) {
        Skeleton.Joints[Idx].InverseBindMatrix = glm::inverse(BindModel[Idx]);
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

[[nodiscard]] asset::SpringBoneJointDesc MakeSpringJoint(
    const char* Name,
    f32 Stiffness,
    f32 GravityPower,
    f32 DragForce,
    f32 HitRadius
) {
    asset::SpringBoneJointDesc Joint{};
    Joint.JointName = Name;
    Joint.Stiffness = Stiffness;
    Joint.GravityPower = GravityPower;
    Joint.DragForce = DragForce;
    Joint.HitRadius = HitRadius;
    return Joint;
}

[[nodiscard]] asset::SpringBoneSpringDesc MakeHairSpring(f32 Stiffness, f32 GravityPower, f32 DragForce) {
    asset::SpringBoneSpringDesc Spring{};
    Spring.Name = "Hair";
    for (const char* Name : {"HairA", "HairB", "HairC", "HairD"}) {
        Spring.Joints.push_back(MakeSpringJoint(Name, Stiffness, GravityPower, DragForce, 0.0f));
    }
    return Spring;
}

[[nodiscard]] asset::SpringBoneSpringDesc MakeRibbonSpring(
    f32 Stiffness,
    f32 GravityPower,
    f32 DragForce,
    f32 HitRadius
) {
    asset::SpringBoneSpringDesc Spring{};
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

// Standalone pose evaluation + solver driver (no AnimationSystem / Runtime).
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

    explicit SolverHarness(const asset::SpringBoneSetDesc& Desc) {
        LocalPoses.resize(Skeleton.Joints.size());
        for (usize Idx = 0; Idx < Skeleton.Joints.size(); ++Idx) {
            LocalPoses[Idx].Translation = Skeleton.Joints[Idx].BindTranslation;
            LocalPoses[Idx].Rotation = Skeleton.Joints[Idx].BindRotation;
            LocalPoses[Idx].Scale = Skeleton.Joints[Idx].BindScale;
        }
        anim::BuildSpringBoneRig(Skeleton, Desc, 512u, Rig);
        anim::PrepareSpringBoneSimulation(Rig, State);
        Input.DeltaSeconds = 1.0f / 60.0f;
        Input.TickSeconds = 1.0f / 60.0f;
    }

    void EvaluateRestPose() {
        const usize Count = Skeleton.Joints.size();
        RestModel.resize(Count);
        Model.resize(Count);
        Skin.resize(Count);
        for (usize Idx = 0; Idx < Count; ++Idx) {
            const i32 Parent = Skeleton.Joints[Idx].ParentIndex;
            const core::Mat4 Local = LocalPoses[Idx].ToMatrix();
            RestModel[Idx] = (Parent >= 0) ? (RestModel[static_cast<usize>(Parent)] * Local) : Local;
            Model[Idx] = RestModel[Idx];
            Skin[Idx] = Model[Idx] * Skeleton.Joints[Idx].InverseBindMatrix;
        }
    }

    void Tick() {
        EvaluateRestPose();
        Input.SimTimeSeconds += static_cast<f64>(Input.DeltaSeconds);
        anim::StepSpringBones(Skeleton, Tuning, Input, LocalPoses, Model, Skin, Rig, State);
    }

    [[nodiscard]] core::Vec3 JointPos(usize Idx) const {
        return core::Vec3{Model[Idx][3]};
    }
    [[nodiscard]] core::Vec3 RestPos(usize Idx) const {
        return core::Vec3{RestModel[Idx][3]};
    }

    [[nodiscard]] f32 MaxBoneLengthError() const {
        f32 MaxError = 0.0f;
        for (usize Idx = 0; Idx < Skeleton.Joints.size(); ++Idx) {
            const i32 Parent = Skeleton.Joints[Idx].ParentIndex;
            if (Parent < 0) {
                continue;
            }
            const f32 Len = glm::length(JointPos(Idx) - JointPos(static_cast<usize>(Parent)));
            const f32 RestLen = glm::length(RestPos(Idx) - RestPos(static_cast<usize>(Parent)));
            MaxError = std::max(MaxError, std::abs(Len - RestLen));
        }
        return MaxError;
    }

    [[nodiscard]] f32 MaxDeviationFromRest() const {
        f32 MaxError = 0.0f;
        for (usize Idx = 0; Idx < Skeleton.Joints.size(); ++Idx) {
            MaxError = std::max(MaxError, glm::length(JointPos(Idx) - RestPos(Idx)));
        }
        return MaxError;
    }
};

[[nodiscard]] f32 DistanceToSegment(const core::Vec3& Point, const core::Vec3& SegA, const core::Vec3& SegB) {
    const core::Vec3 Seg = SegB - SegA;
    const f32 LenSq = glm::dot(Seg, Seg);
    const f32 Param = (LenSq > 1e-12f) ? std::clamp(glm::dot(Point - SegA, Seg) / LenSq, 0.0f, 1.0f) : 0.0f;
    return glm::length(Point - (SegA + Seg * Param));
}

[[nodiscard]] u64 HashSkinningPalettes(const runtime::Runtime& Engine) {
    u64 Hash = 0xCBF29CE484222325ULL;
    const auto Mix = [&Hash](u32 Bits) {
        Hash ^= static_cast<u64>(Bits);
        Hash *= 0x100000001B3ULL;
    };
    for (const world::EntityId Entity : Engine.GetWorld().GetAliveEntitiesSorted()) {
        const auto Palette = Engine.GetAnimation().FindSkinningPalette(Entity);
        Mix(static_cast<u32>(Palette.size()));
        for (const core::Mat4& Matrix : Palette) {
            for (int Col = 0; Col < 4; ++Col) {
                for (int Row = 0; Row < 4; ++Row) {
                    u32 Bits = 0;
                    const f32 Val = Matrix[Col][Row];
                    std::memcpy(&Bits, &Val, sizeof(Bits));
                    Mix(Bits);
                }
            }
        }
    }
    return Hash;
}

[[nodiscard]] runtime::RuntimeConfig MakeM5SceneConfig(const char* InstanceName, u32 WorkerThreads) {
    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = InstanceName;
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Disabled;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDirectory = GetContentDirectory().string();
    Cfg.InitialScenePath = "engine://scenes/m5_humanoid_showcase.scene.json";
    Cfg.FixedTimestepSeconds = 1.0 / 60.0;
    Cfg.RandomSeed = 0x504C414E415F4D36ULL;
    Cfg.DeterministicClock = true;
    Cfg.WorkerThreads = WorkerThreads;
    Cfg.EnableHotReload = false;
    return Cfg;
}

}  // namespace

#if defined(PLANA_HAS_COOKER)
TEST_CASE(
    "M6 SpringBone cooker normalizes VRM 1.0 VRMC_springBone and VRM 0.x secondaryAnimation",
    "[asset][cooker][springbone][m6]"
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
        const nlohmann::json Gltf = nlohmann::json::parse(R"({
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

        const cooker::VrmRawSpringBoneData Raw = cooker::ExtractVrmSpringBones(Gltf);
        CHECK_FALSE(Raw.FromVrm0);
        REQUIRE(Raw.Colliders.size() == 3u);
        REQUIRE(Raw.Springs.size() == 1u);
        CHECK(Raw.Springs[0].Joints.size() == 4u);
        CHECK(Raw.Springs[0].CenterNodeIndex == 1);

        const asset::SpringBoneSetDesc Set = cooker::BuildCookedSpringBones(Raw, Skeleton, NodeToJoint, false);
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
        const asset::SpringBoneSpringDesc& Spring = Set.Springs[0];
        CHECK(Spring.Name == "Hair");
        CHECK(Spring.CenterJointName == "Head");
        CHECK(Spring.ColliderGroupIndices == std::vector<u32>{0u, 1u});
        REQUIRE(Spring.Joints.size() == 3u);
        CHECK(Spring.Joints[0].JointName == "HairA");
        CHECK(Spring.Joints[0].HitRadius == Catch::Approx(0.02f));
        CHECK(Spring.Joints[0].Stiffness == Catch::Approx(0.8f));
        CHECK(Spring.Joints[0].GravityPower == Catch::Approx(0.3f));
        CHECK(Spring.Joints[0].GravityDir.x == Catch::Approx(0.6f));
        CHECK(Spring.Joints[0].GravityDir.y == Catch::Approx(-0.8f));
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
        CHECK(Spring.Joints[2].GravityDir.y == Catch::Approx(-1.0f));
        // The non-skinned tail node became a virtual tail in HairC's local space.
        CHECK(Spring.EndTailLocalOffset.y == Catch::Approx(-0.1f));

        // -Z -> +Z facing normalization rotates world-space gravity by 180 degrees around +Y while
        // joint-local collider offsets stay untouched.
        const asset::SpringBoneSetDesc Flipped = cooker::BuildCookedSpringBones(Raw, Skeleton, NodeToJoint, true);
        REQUIRE(Flipped.Springs.size() == 1u);
        CHECK(Flipped.Springs[0].Joints[0].GravityDir.x == Catch::Approx(-0.6f));
        CHECK(Flipped.Springs[0].Joints[0].GravityDir.y == Catch::Approx(-0.8f));
        CHECK(Flipped.Colliders[0].Offset.z == Catch::Approx(0.02f));

        // .avatar.json round trip (and joint index resolution by name).
        asset::HumanoidAvatarData Avatar{};
        Avatar.SkeletonLogicalPath = Skeleton.LogicalPath;
        Avatar.SpringBones = Set;
        const std::string JsonText = asset::SerializeHumanoidAvatarToJson(Avatar);
        const nlohmann::json Parsed = nlohmann::json::parse(JsonText);
        REQUIRE(Parsed.contains("spring_bones"));
        CHECK(Parsed["spring_bones"]["colliders"].size() == 2u);
        CHECK(Parsed["spring_bones"]["colliders"][1]["shape"] == "capsule");
        CHECK(Parsed["spring_bones"]["springs"][0]["joints"][0]["joint_name"] == "HairA");
        // Unlimited joints keep the pre-M8 avatar JSON (no "max_angle_rad" key).
        CHECK_FALSE(Parsed["spring_bones"]["springs"][0]["joints"][0].contains("max_angle_rad"));
        CHECK(Parsed["spring_bones"]["springs"][0]["joints"][1]["max_angle_rad"] == Catch::Approx(0.5f));
        CHECK_FALSE(Parsed["spring_bones"]["springs"][0]["joints"][0].contains("pose_pull"));
        CHECK(Parsed["spring_bones"]["springs"][0]["joints"][1]["pose_pull"] == Catch::Approx(0.1f));
        CHECK_FALSE(Parsed["spring_bones"]["springs"][0]["joints"][1].contains("rigid"));
        CHECK(Parsed["spring_bones"]["springs"][0]["joints"][2]["rigid"] == true);

        asset::HumanoidAvatarData Reloaded{};
        REQUIRE(asset::ParseHumanoidAvatarFromJson(JsonText, Reloaded, &Skeleton));
        REQUIRE(Reloaded.SpringBones.Springs.size() == 1u);
        CHECK(Reloaded.SpringBones.TotalJointCount() == 3u);
        CHECK(Reloaded.SpringBones.Colliders.size() == 2u);
        CHECK(Reloaded.SpringBones.Colliders[0].JointIndex == 1);
        CHECK(Reloaded.SpringBones.Colliders[1].Shape == asset::SpringBoneColliderShape::Capsule);
        CHECK(Reloaded.SpringBones.Colliders[1].Tail.y == Catch::Approx(1.3f));
        CHECK(Reloaded.SpringBones.Springs[0].Joints[2].JointIndex == 4);
        CHECK(Reloaded.SpringBones.Springs[0].CenterJointIndex == 1);
        CHECK(Reloaded.SpringBones.Springs[0].EndTailLocalOffset.y == Catch::Approx(-0.1f));
        CHECK(Reloaded.SpringBones.Springs[0].Joints[0].GravityDir.x == Catch::Approx(0.6f));
        CHECK(Reloaded.SpringBones.Springs[0].Joints[0].MaxAngleRad == 0.0f);
        CHECK(Reloaded.SpringBones.Springs[0].Joints[1].MaxAngleRad == Catch::Approx(0.5f));
        CHECK(Reloaded.SpringBones.Springs[0].Joints[1].PosePull == Catch::Approx(0.1f));
        CHECK(Reloaded.SpringBones.Springs[0].Joints[1].SideJointNames == std::vector<std::string>{"HairA"});
        CHECK_FALSE(Reloaded.SpringBones.Springs[0].Joints[1].Rigid);
        CHECK(Reloaded.SpringBones.Springs[0].Joints[2].Rigid);

        // Avatars cooked before M6 (no "spring_bones" key) still load.
        asset::HumanoidAvatarData Legacy{};
        nlohmann::json LegacyJson = Parsed;
        LegacyJson.erase("spring_bones");
        REQUIRE(asset::ParseHumanoidAvatarFromJson(LegacyJson.dump(), Legacy, &Skeleton));
        CHECK(Legacy.SpringBones.IsEmpty());
        CHECK_FALSE(nlohmann::json::parse(asset::SerializeHumanoidAvatarToJson(Legacy)).contains("spring_bones"));
    }

    SECTION("VRM 0.x secondaryAnimation") {
        const nlohmann::json Gltf = nlohmann::json::parse(R"({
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

        const cooker::VrmRawSpringBoneData Raw = cooker::ExtractVrmSpringBones(Gltf);
        CHECK(Raw.FromVrm0);
        REQUIRE(Raw.Colliders.size() == 2u);
        // Unity left-handed node-local offset -> glTF right-handed node-local offset (Z flipped).
        CHECK(Raw.Colliders[0].Offset.x == Catch::Approx(0.01f));
        CHECK(Raw.Colliders[0].Offset.z == Catch::Approx(-0.02f));
        REQUIRE(Raw.Springs.size() == 1u);
        CHECK(Raw.Springs[0].ExpandDescendants);

        // VRM 0.x models are normalized from -Z to +Z facing while cooking.
        const asset::SpringBoneSetDesc Set = cooker::BuildCookedSpringBones(Raw, Skeleton, NodeToJoint, true);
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
        for (const asset::SpringBoneSpringDesc& Spring : Set.Springs) {
            CHECK(Spring.ColliderGroupIndices == std::vector<u32>{0u});
            CHECK(Spring.CenterJointName.empty());
            // Leaf bones swing toward a virtual tail 7 cm past the bone.
            CHECK(glm::length(Spring.EndTailLocalOffset) == Catch::Approx(0.07f).margin(1e-5));
            for (const asset::SpringBoneJointDesc& Joint : Spring.Joints) {
                CHECK(Joint.Stiffness == Catch::Approx(0.6f));
                CHECK(Joint.GravityPower == Catch::Approx(0.2f));
                CHECK(Joint.DragForce == Catch::Approx(0.3f));
                CHECK(Joint.HitRadius == Catch::Approx(0.03f));
                CHECK(Joint.GravityDir.x == Catch::Approx(-0.6f));
                CHECK(Joint.GravityDir.y == Catch::Approx(-0.8f));
            }
        }
        // HairC hangs straight down from HairB, HairSide extends along +X from HairA.
        CHECK(Set.Springs[0].EndTailLocalOffset.y == Catch::Approx(-0.07f).margin(1e-5));
        CHECK(Set.Springs[1].EndTailLocalOffset.x == Catch::Approx(0.07f).margin(1e-5));
    }

    SECTION("Non-VRM glTF yields no spring data") {
        const cooker::VrmRawSpringBoneData Raw =
            cooker::ExtractVrmSpringBones(nlohmann::json::parse(R"({"nodes": []})"));
        CHECK(Raw.IsEmpty());
        CHECK(cooker::BuildCookedSpringBones(Raw, Skeleton, NodeToJoint, false).IsEmpty());
    }
}
#endif

TEST_CASE(
    "M6 cooked VRoid VRM 0.x sample carries normalized spring bone chains and colliders",
    "[asset][cooker][vrm][springbone][m6]"
) {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const asset::HumanoidAvatarPtr Avatar = Assets.FindOrLoadAvatar("vroid_sample_a/avatar");
    REQUIRE(Avatar != nullptr);
    const asset::SkeletonLease SkelLease = Assets.AdoptLease(Assets.LoadSkeletonSync("vroid_sample_a/skeleton"));
    const asset::SkeletonAssetPtr Skeleton = Assets.GetSkeleton(SkelLease);
    REQUIRE(Skeleton != nullptr);

    const asset::SpringBoneSetDesc& Set = Avatar->SpringBones;
    REQUIRE_FALSE(Set.IsEmpty());
    // vroid_sample_a.vrm: 10 collider groups holding 22 sphere colliders, 10 bone groups.
    CHECK(Set.ColliderGroups.size() == 10u);
    CHECK(Set.Colliders.size() == 22u);
    CHECK(Set.Springs.size() >= 10u);
    CHECK(Set.TotalJointCount() >= 30u);

    std::vector<core::Mat4> BindModel;
    asset::ComputeSkeletonBindModelMatrices(*Skeleton, BindModel);

    for (const asset::SpringBoneColliderDesc& Collider : Set.Colliders) {
        INFO("Collider joint: " << Collider.JointName);
        REQUIRE(Collider.JointIndex >= 0);
        CHECK(Skeleton->Joints[static_cast<usize>(Collider.JointIndex)].Name == Collider.JointName);
        CHECK(Collider.Shape == asset::SpringBoneColliderShape::Sphere);
        CHECK(Collider.Radius > 0.0f);
        CHECK(Collider.Radius < 0.5f);
        // Body colliders sit inside the normalized (+Y up, feet at Y = 0) character volume.
        const core::Vec3 ModelPos{
            BindModel[static_cast<usize>(Collider.JointIndex)] * core::Vec4{Collider.Offset, 1.0f}
        };
        CHECK(ModelPos.y > 0.3f);
        CHECK(ModelPos.y < Avatar->TotalHeightM + 0.2f);
        CHECK(std::abs(ModelPos.x) < 1.0f);
        CHECK(std::abs(ModelPos.z) < 0.5f);
    }

    bool AnyColliderGroupReferenced = false;
    for (const asset::SpringBoneSpringDesc& Spring : Set.Springs) {
        INFO("Spring: " << Spring.Name);
        REQUIRE_FALSE(Spring.Joints.empty());
        AnyColliderGroupReferenced = AnyColliderGroupReferenced || !Spring.ColliderGroupIndices.empty();
        for (const u32 GroupIdx : Spring.ColliderGroupIndices) {
            CHECK(GroupIdx < Set.ColliderGroups.size());
        }
        // VRM 0.x leaf bones always get a 7 cm virtual tail.
        CHECK(glm::length(Spring.EndTailLocalOffset) == Catch::Approx(0.07f).margin(1e-4));
        for (usize Idx = 0; Idx < Spring.Joints.size(); ++Idx) {
            const asset::SpringBoneJointDesc& Joint = Spring.Joints[Idx];
            REQUIRE(Joint.JointIndex >= 0);
            CHECK(Skeleton->Joints[static_cast<usize>(Joint.JointIndex)].Name == Joint.JointName);
            CHECK(glm::length(Joint.GravityDir) == Catch::Approx(1.0f).margin(1e-4));
            CHECK(Joint.Stiffness >= 0.0f);
            CHECK(Joint.DragForce >= 0.0f);
            CHECK(Joint.DragForce <= 1.0f);
            if (Idx > 0u) {
                CHECK(
                    Skeleton->Joints[static_cast<usize>(Joint.JointIndex)].ParentIndex ==
                    Spring.Joints[Idx - 1u].JointIndex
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

    const asset::HumanoidAvatarPtr Mpfb2Avatar = Assets.FindOrLoadAvatar("mpfb2_human/avatar");
    REQUIRE(Mpfb2Avatar != nullptr);
    CHECK(Mpfb2Avatar->SpringBones.IsEmpty());

    Assets.Shutdown();
    Vfs.Shutdown();
    Jobs.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("M6 SpringBone solver preserves bone lengths and converges to rest", "[anim][springbone][m6]") {
    asset::SpringBoneSetDesc Desc{};
    Desc.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.4f));
    Desc.Springs.push_back(MakeRibbonSpring(1.0f, 0.0f, 0.4f, 0.0f));
    SolverHarness Harness(Desc);

    REQUIRE(Harness.Rig.RigBuilt);
    CHECK(Harness.Rig.ChainCount == 2u);
    CHECK(Harness.Rig.SimJoints.size() == 5u);  // HairA..C + RibA..B (last joints are tails only)
    CHECK(Harness.Rig.Nodes.size() == 7u);

    // No external force, no motion: the solver leaves the animated pose alone.
    for (int Tick = 0; Tick < 10; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.State.SimInitialized);
    CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
    CHECK(Harness.State.LastSubsteps == Harness.Tuning.Substeps);

    // Shove the character sideways for a few ticks, then let it settle.
    const core::Vec3* TailBuffer = Harness.State.CurrentTails.data();
    f32 PeakDeviation = 0.0f;
    for (int Tick = 0; Tick < 12; ++Tick) {
        Harness.Input.EntityWorldPos = Harness.Input.EntityWorldPos.Translated(core::Vec3{0.05f, 0.0f, 0.02f});
        Harness.Tick();
        PeakDeviation = std::max(PeakDeviation, Harness.MaxDeviationFromRest());
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);
    }
    CHECK(PeakDeviation > 0.02f);

    for (int Tick = 0; Tick < 900; ++Tick) {
        Harness.Tick();
        REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-4f);

    // Non-spring joints are never touched and stepping never reallocates the state buffers.
    CHECK(Harness.JointPos(HeadJoint) == Harness.RestPos(HeadJoint));
    CHECK(Harness.State.CurrentTails.data() == TailBuffer);

    // Skinning palette stays consistent with the solved model matrices.
    for (usize Idx = 0; Idx < Harness.Skeleton.Joints.size(); ++Idx) {
        const core::Mat4 Expected = Harness.Model[Idx] * Harness.Skeleton.Joints[Idx].InverseBindMatrix;
        for (int Col = 0; Col < 4; ++Col) {
            for (int Row = 0; Row < 4; ++Row) {
                CHECK(Harness.Skin[Idx][Col][Row] == Expected[Col][Row]);
            }
        }
    }
}

TEST_CASE("M6 SpringBone gravity and deterministic wind field displace chains", "[anim][springbone][m6]") {
    SECTION("Gravity droops a horizontal ribbon") {
        asset::SpringBoneSetDesc Desc{};
        Desc.Springs.push_back(MakeRibbonSpring(0.2f, 1.0f, 0.4f, 0.0f));
        SolverHarness Harness(Desc);
        for (int Tick = 0; Tick < 240; ++Tick) {
            Harness.Tick();
        }
        CHECK(Harness.JointPos(RibCJoint).y < Harness.RestPos(RibCJoint).y - 0.05f);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);

        // The per-entity gravity multiplier (SpringBoneComponent.gravity_scale) scales the droop.
        SolverHarness Weightless(Desc);
        Weightless.Input.GravityScale = 0.0f;
        for (int Tick = 0; Tick < 240; ++Tick) {
            Weightless.Tick();
        }
        CHECK(Weightless.MaxDeviationFromRest() < 1e-6f);
    }

    SECTION("Wind pushes a hanging chain downwind") {
        asset::SpringBoneSetDesc Desc{};
        Desc.Springs.push_back(MakeHairSpring(0.3f, 0.0f, 0.4f));
        SolverHarness Harness(Desc);
        Harness.Tuning.Wind.Direction = core::Vec3{1.0f, 0.0f, 0.0f};
        Harness.Tuning.Wind.Strength = 1.0f;
        Harness.Tuning.Wind.GustAmplitude = 0.5f;
        for (int Tick = 0; Tick < 240; ++Tick) {
            Harness.Tick();
        }
        CHECK(Harness.JointPos(HairDJoint).x > Harness.RestPos(HairDJoint).x + 0.03f);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);

        // Wind is world-space: turning the character 180 degrees pushes it the other way in model space.
        SolverHarness Turned(Desc);
        Turned.Tuning = Harness.Tuning;
        Turned.Input.EntityWorldRot = glm::angleAxis(glm::radians(180.0f), core::Vec3{0.0f, 1.0f, 0.0f});
        for (int Tick = 0; Tick < 240; ++Tick) {
            Turned.Tick();
        }
        CHECK(Turned.JointPos(HairDJoint).x < Turned.RestPos(HairDJoint).x - 0.03f);

        // SpringBoneComponent.wind_scale == 0 opts a character out of the wind field.
        SolverHarness Sheltered(Desc);
        Sheltered.Tuning = Harness.Tuning;
        Sheltered.Input.WindScale = 0.0f;
        for (int Tick = 0; Tick < 60; ++Tick) {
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

        const core::DVec3 PosA{10.0, 1.5, -4.0};
        const core::Vec3 Sample1 = anim::EvaluateSpringBoneWind(Wind, 3.25, PosA);
        const core::Vec3 Sample2 = anim::EvaluateSpringBoneWind(Wind, 3.25, PosA);
        CHECK(Sample1.x == Sample2.x);
        CHECK(Sample1.y == 0.0f);
        CHECK(Sample1.z == 0.0f);
        // Bounded by strength +/- gust amplitude along the normalized direction.
        CHECK(Sample1.x >= 0.25f - 1e-5f);
        CHECK(Sample1.x <= 0.75f + 1e-5f);
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.75, PosA).x != Sample1.x);
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.25, core::DVec3{11.0, 1.5, -4.0}).x != Sample1.x);
        // Positions on the same wave front (perpendicular to the wind) share the same gust phase.
        CHECK(anim::EvaluateSpringBoneWind(Wind, 3.25, core::DVec3{10.0, 9.0, 7.0}).x == Sample1.x);

        Wind.Direction = core::Vec3{0.0f, 0.0f, 0.0f};
        CHECK(glm::length(anim::EvaluateSpringBoneWind(Wind, 3.25, PosA)) == 0.0f);
    }
}

TEST_CASE("M6 SpringBone tails never end inside sphere or capsule colliders", "[anim][springbone][collision][m6]") {
    constexpr f32 HitRadius = 0.02f;
    constexpr f32 ColliderRadius = 0.1f;
    constexpr f32 Tolerance = 1.5e-3f;

    const auto RunScenario = [&](bool UseCapsule, bool WithCollider, f32& OutMinClearance) {
        asset::SpringBoneSetDesc Desc{};
        asset::SpringBoneColliderDesc Collider{};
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
        Desc.Colliders.push_back(Collider);
        Desc.ColliderGroups.push_back(asset::SpringBoneColliderGroupDesc{.Name = "Body", .ColliderIndices = {0u}});
        asset::SpringBoneSpringDesc Ribbon = MakeRibbonSpring(0.05f, 1.2f, 0.3f, HitRadius);
        if (WithCollider) {
            Ribbon.ColliderGroupIndices.push_back(0u);
        }
        Desc.Springs.push_back(std::move(Ribbon));

        SolverHarness Harness(Desc);
        Harness.Tuning.Wind.Direction = core::Vec3{0.0f, 0.0f, 1.0f};
        Harness.Tuning.Wind.Strength = 0.15f;
        Harness.Tuning.Wind.GustAmplitude = 0.3f;
        CHECK(Harness.Rig.Colliders.size() == 1u);

        OutMinClearance = 1.0e9f;
        for (int Tick = 0; Tick < 420; ++Tick) {
            // The character sways so the colliders (attached to Root) and the chain keep moving.
            const f64 Phase = static_cast<f64>(Tick) * 0.05;
            Harness.Input.EntityWorldPos = core::WorldPos64{0.08 * std::sin(Phase), 0.0, 0.05 * std::cos(Phase * 1.7)};
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);

            const core::Vec3 PointA{Harness.Model[0] * core::Vec4{Collider.Offset, 1.0f}};
            const core::Vec3 PointB{Harness.Model[0] * core::Vec4{Collider.Tail, 1.0f}};
            // Tails of the simulated joints RibA / RibB are the solved RibB / RibC joint positions.
            for (usize Tail = RibAJoint + 1u; Tail <= RibCJoint; ++Tail) {
                const f32 Clearance =
                    DistanceToSegment(Harness.JointPos(Tail), PointA, PointB) - (ColliderRadius + HitRadius);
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

TEST_CASE("M8 SpringBone max angle cone and quality counters", "[anim][springbone][m8]") {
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
            const core::Vec3 Swung = glm::normalize(Harness.JointPos(Joint + 1u) - Harness.JointPos(Joint));
            Worst = std::max(Worst, std::acos(std::clamp(glm::dot(RestUnderParent, Swung), -1.0f, 1.0f)));
        }
        return Worst;
    };

    asset::SpringBoneSetDesc Free{};
    Free.Springs.push_back(MakeRibbonSpring(0.05f, 2.0f, 0.4f, 0.0f));
    SolverHarness Unlimited(Free);
    for (int Tick = 0; Tick < 240; ++Tick) {
        Unlimited.Tick();
    }
    CHECK(MaxSwing(Unlimited) > MaxAngle + 0.3f);
    CHECK(Unlimited.State.LastAngleClamps == 0u);
    CHECK(Unlimited.State.LastPenetrations == 0u);

    // ... while a MaxAngleRad limit keeps every tail inside its cone around the rest direction.
    asset::SpringBoneSetDesc Limited = Free;
    for (asset::SpringBoneJointDesc& Joint : Limited.Springs[0].Joints) {
        Joint.MaxAngleRad = MaxAngle;
    }
    SolverHarness Clamped(Limited);
    REQUIRE(Clamped.Rig.SimJoints.size() == 2u);
    CHECK(Clamped.Rig.SimJoints[0].MaxAngleRad == Catch::Approx(MaxAngle));
    f32 PeakSpeed = 0.0f;
    for (int Tick = 0; Tick < 240; ++Tick) {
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
    asset::SpringBoneSetDesc Wide = Free;
    Wide.Springs[0].Joints[0].MaxAngleRad = 4.0f;
    Wide.Springs[0].Joints[1].MaxAngleRad = -1.0f;
    anim::SpringBoneRig WideRig;
    anim::BuildSpringBoneRig(Clamped.Skeleton, Wide, 512u, WideRig);
    REQUIRE(WideRig.SimJoints.size() == 2u);
    CHECK(WideRig.SimJoints[0].MaxAngleRad == 0.0f);
    CHECK(WideRig.SimJoints[1].MaxAngleRad == 0.0f);

    // Penetration counter: a collider under the ribbon pushes tails out every substep.
    asset::SpringBoneSetDesc Blocked = Free;
    asset::SpringBoneColliderDesc Collider{};
    Collider.JointName = "Root";
    Collider.Radius = 0.1f;
    Collider.Offset = core::Vec3{0.25f, 1.38f, 0.0f};
    Collider.Tail = Collider.Offset;
    Blocked.Colliders.push_back(Collider);
    Blocked.ColliderGroups.push_back(asset::SpringBoneColliderGroupDesc{.Name = "Body", .ColliderIndices = {0u}});
    Blocked.Springs[0].ColliderGroupIndices.push_back(0u);
    SolverHarness Pushed(Blocked);
    for (int Tick = 0; Tick < 120; ++Tick) {
        Pushed.Tick();
    }
    CHECK(Pushed.State.LastPenetrations > 0u);

    // A zero-dt evaluation leaves the counters of the last committed tick untouched.
    const u32 Clamps = Clamped.State.LastAngleClamps;
    Clamped.Input.DeltaSeconds = 0.0f;
    Clamped.Tick();
    CHECK(Clamped.State.LastAngleClamps == Clamps);
}

TEST_CASE("M8 SpringBone substeps follow the animated pose through the tick", "[anim][springbone][m8]") {
    // The head shakes, then stops, swinging a hair chain against its angle limits. Substeps must move the joints
    // along the head's path: if the first substep took the whole tick's motion, the tails would get several times
    // the real velocity and the chain would whip harder the more substeps run (3.6x tip speed at 4 substeps).
    asset::SpringBoneSetDesc Desc{};
    Desc.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.4f));
    for (asset::SpringBoneJointDesc& Joint : Desc.Springs[0].Joints) {
        Joint.MaxAngleRad = 0.3f;
    }
    const auto PeakWhip = [&Desc](u32 Substeps) {
        SolverHarness Harness(Desc);
        Harness.Tuning.Substeps = Substeps;
        // The whole head motion turns into swing, so the chain whips as far as the angle limits allow.
        Harness.Tuning.AnchorInertiaScale = 1.0f;
        f32 PeakLag = 0.0f;
        f32 PeakSpeed = 0.0f;
        core::Vec3 PrevTip{0.0f};
        core::Vec3 PrevRestTip{0.0f};
        for (int Tick = 0; Tick < 150; ++Tick) {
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
            const core::Vec3 Tip = Harness.JointPos(HairDJoint);
            const core::Vec3 RestTip = Harness.RestPos(HairDJoint);
            if (Tick > 0) {
                PeakSpeed = std::max(PeakSpeed, glm::length((Tip - PrevTip) - (RestTip - PrevRestTip)) * 60.0f);
            }
            PrevTip = Tip;
            PrevRestTip = RestTip;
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

TEST_CASE("M8 SpringBone chains ride their anchor bone by the anchor inertia share", "[anim][springbone][m8]") {
    // The head shakes with a hair chain hanging from it (no gravity, so only the head motion swings it). With
    // anchor inertia 0 the chain rides the head rigidly; at 0.2 only a fifth of the head motion is left behind.
    asset::SpringBoneSetDesc Desc{};
    Desc.Springs.push_back(MakeHairSpring(0.2f, 0.0f, 0.4f));
    const auto PeakLag = [&Desc](f32 TuningScale, f32 EntityScale) {
        SolverHarness Harness(Desc);
        REQUIRE(Harness.Rig.AnchorJoints.size() == 1u);
        CHECK(Harness.Rig.AnchorJoints[0] == HeadJoint);
        for (const anim::SpringBoneSimJoint& Joint : Harness.Rig.SimJoints) {
            CHECK(Joint.AnchorIndex == 0);
        }
        Harness.Tuning.AnchorInertiaScale = TuningScale;
        Harness.Input.AnchorInertiaScale = EntityScale;
        f32 Peak = 0.0f;
        for (int Tick = 0; Tick < 90; ++Tick) {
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
    REQUIRE(Store.LoadFromJsonString(R"({"inertia": {"anchor_inertia_scale": 0.25}})"));
    CHECK(Store.GetParams().AnchorInertiaScale == Catch::Approx(0.25f));
    REQUIRE(Store.LoadFromJsonString(R"({"inertia": {"anchor_inertia_scale": 3.0}})"));
    CHECK(Store.GetParams().AnchorInertiaScale == Catch::Approx(1.0f));
}

TEST_CASE("M8 SpringBone pose pull returns soft chains to the animated pose", "[anim][springbone][m8]") {
    // KawaiiPhysics-style pull: with no VRM stiffness a shoved chain only comes back through PosePull, which moves
    // the tail a fixed share of the way to its animated position each 60 Hz step (rate-independent under substeps).
    const auto ShoveAndSettle = [](f32 PosePull, f32& OutPeak) {
        asset::SpringBoneSetDesc Desc{};
        Desc.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 0.3f));
        for (asset::SpringBoneJointDesc& Joint : Desc.Springs[0].Joints) {
            Joint.PosePull = PosePull;
        }
        SolverHarness Harness(Desc);
        REQUIRE(Harness.Rig.RigBuilt);
        for (const anim::SpringBoneSimJoint& Joint : Harness.Rig.SimJoints) {
            CHECK(Joint.PosePull == Catch::Approx(PosePull));
        }
        OutPeak = 0.0f;
        for (int Tick = 0; Tick < 12; ++Tick) {
            Harness.Input.EntityWorldPos = Harness.Input.EntityWorldPos.Translated(core::Vec3{0.05f, 0.0f, 0.02f});
            Harness.Tick();
            OutPeak = std::max(OutPeak, Harness.MaxDeviationFromRest());
        }
        for (int Tick = 0; Tick < 240; ++Tick) {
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
    asset::SpringBoneSetDesc Bad{};
    Bad.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 0.3f));
    Bad.Springs[0].Joints[0].PosePull = 4.0f;
    Bad.Springs[0].Joints[1].PosePull = std::numeric_limits<f32>::quiet_NaN();
    SolverHarness Clamped(Bad);
    CHECK(Clamped.Rig.SimJoints[0].PosePull == 1.0f);
    CHECK(Clamped.Rig.SimJoints[1].PosePull == 0.0f);
}

TEST_CASE("M8 SpringBone linked strands clear a collider together", "[anim][springbone][m8]") {
    // A leg sphere behind the hair's first tail. Linked strands clear it even past their swing limit, and the strand
    // next to the one it touches swings along (MMD's sideways skirt joints).
    const core::Vec3 Center{0.0f, 1.45f, -0.13f};
    constexpr f32 Radius = 0.05f;
    const auto Run = [&](bool Linked, f32& OutDistance, f32& OutNeighborSwing) {
        asset::SpringBoneSetDesc Desc{};
        Desc.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
        Desc.Springs.push_back(MakeRibbonSpring(1.0f, 0.0f, 0.5f, 0.0f));
        Desc.Springs[0].Joints[0].MaxAngleRad = 0.02f;
        Desc.Springs[0].ColliderGroupIndices = {0u};
        Desc.ColliderGroups.push_back(asset::SpringBoneColliderGroupDesc{.Name = "Leg", .ColliderIndices = {0u}});
        asset::SpringBoneColliderDesc Leg{};
        Leg.JointName = "Root";
        Leg.Offset = Center;
        Leg.Radius = Radius;
        Desc.Colliders.push_back(Leg);
        if (Linked) {
            Desc.Springs[0].Joints[0].SideJointNames = {"RibA"};
            Desc.Springs[1].Joints[0].SideJointNames = {"HairA", "Missing"};
        }
        SolverHarness Harness(Desc);
        for (int Tick = 0; Tick < 120; ++Tick) {
            Harness.Tick();
            REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
        }
        OutDistance = glm::length(Harness.JointPos(HairAJoint + 1u) - Center);
        OutNeighborSwing = glm::length(Harness.JointPos(RibAJoint + 1u) - Harness.RestPos(RibAJoint + 1u));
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
    REQUIRE(Store.LoadFromJsonString(R"({"multipliers": {"side_share": 3.0}})"));
    CHECK(Store.GetParams().SideShare == Catch::Approx(1.0f));
}

TEST_CASE("M8 SpringBone colliders only push out penetration beyond the bind-pose overlap", "[anim][springbone][m8]") {
    // A body sphere already holds the hanging hair's tip in the bind pose (an MMD thigh body around a skirt). The
    // chain must not flip away from it on the first tick, yet the sphere must still push the hair once the body
    // moves further into it.
    asset::SpringBoneSetDesc Desc{};
    asset::SpringBoneColliderDesc Body{};
    Body.JointName = "RibA";  // not simulated here, so its animated pose moves the sphere
    Body.Radius = 0.1f;
    // Sphere center at (0, 1.1, -0.04); the hair tip rests at (0, 1.15, -0.1), 0.078 m from it.
    Body.Offset = core::Vec3{-0.1f, -0.4f, -0.04f};
    Body.Tail = Body.Offset;
    Desc.Colliders.push_back(Body);
    Desc.ColliderGroups.push_back(asset::SpringBoneColliderGroupDesc{.Name = "Body", .ColliderIndices = {0u}});
    Desc.Springs.push_back(MakeHairSpring(1.0f, 0.0f, 0.5f));
    Desc.Springs[0].ColliderGroupIndices.push_back(0u);

    SolverHarness Harness(Desc);
    const anim::SpringBoneSimJoint& Last = Harness.Rig.SimJoints.back();
    REQUIRE(Last.ColliderRefCount == 1u);
    CHECK(Harness.Rig.ColliderAllowances[Last.ColliderAllowanceBegin] == Catch::Approx(0.1f - 0.0781f).margin(1e-3));
    for (int Tick = 0; Tick < 30; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-4f);

    // The body moves 5 cm toward the hair: the tip is pushed out again, without flipping the chain.
    Harness.LocalPoses[RibAJoint].Translation.z -= 0.05f;
    for (int Tick = 0; Tick < 30; ++Tick) {
        Harness.Tick();
        REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    }
    const f32 Pushed = Harness.MaxDeviationFromRest();
    CHECK(Pushed > 0.01f);
    CHECK(Pushed < 0.1f);
}

TEST_CASE("M8 SpringBone locked rigid chains only move for colliders", "[anim][springbone][m8]") {
    // An all-rigid hair chain (an MMD skirt strip on locked joints) with a body sphere: it becomes one locked rod
    // that holds its animated pose, gets pushed aside when the sphere moves into its tip, and snaps back after.
    asset::SpringBoneSetDesc Desc{};
    asset::SpringBoneColliderDesc Body{};
    Body.JointName = "RibA";
    Body.Radius = 0.05f;
    Body.Offset = core::Vec3{-0.1f, -0.35f, -0.25f};  // (0, 1.15, -0.25): 0.15 m behind the hair tip
    Body.Tail = Body.Offset;
    Desc.Colliders.push_back(Body);
    Desc.ColliderGroups.push_back(asset::SpringBoneColliderGroupDesc{.Name = "Body", .ColliderIndices = {0u}});
    Desc.Springs.push_back(MakeHairSpring(1.0f, 1.0f, 0.5f));
    Desc.Springs[0].ColliderGroupIndices.push_back(0u);
    for (asset::SpringBoneJointDesc& Joint : Desc.Springs[0].Joints) {
        Joint.Rigid = true;
    }
    SolverHarness Harness(Desc);
    REQUIRE(Harness.Rig.SimJoints.size() == 1u);
    CHECK(Harness.Rig.SimJoints[0].Locked);
    CHECK(Harness.Rig.SimJoints[0].TailPathCount == 3u);
    for (int Tick = 0; Tick < 20; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-5f);  // gravity does not move a locked rod

    Harness.LocalPoses[RibAJoint].Translation.z += 0.14f;  // the sphere now holds the tip
    Harness.Tick();
    const core::Vec3 Sphere = Harness.JointPos(RibAJoint) + core::Vec3{-0.1f, -0.35f, -0.25f};
    CHECK(glm::length(Harness.JointPos(HairDJoint) - Sphere) > 0.05f - 1e-4f);
    CHECK(Harness.MaxDeviationFromRest() > 0.02f);
    REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);

    Harness.LocalPoses[RibAJoint].Translation.z -= 0.14f;
    Harness.Tick();
    CHECK(Harness.MaxDeviationFromRest() < 1e-5f);
}

TEST_CASE("M8 SpringBone locked rods collide along their length and carry their colliders", "[anim][springbone][m8]") {
    // A locked hair rod hangs from (0, 1.6, -0.1) to (0, 1.15, -0.1). A sphere on RibA moves into the middle of the
    // rod (far from its tip), and a collider on HairD (the rod's end) follows the solved rod.
    asset::SpringBoneSetDesc Desc{};
    asset::SpringBoneColliderDesc Body{};
    Body.JointName = "RibA";
    Body.Radius = 0.05f;
    Body.Offset = core::Vec3{-0.1f, -0.125f, -0.2f};  // (0, 1.375, -0.2): 0.1 m behind the middle of the rod
    Body.Tail = Body.Offset;
    asset::SpringBoneColliderDesc HairEnd{};
    HairEnd.JointName = "HairD";
    HairEnd.Radius = 0.02f;
    HairEnd.Offset = core::Vec3{0.4f, 0.35f, 0.1f};  // at the ribbon's tip (0.4, 1.5, 0) in the bind pose
    HairEnd.Tail = HairEnd.Offset;
    Desc.Colliders = {Body, HairEnd};
    Desc.ColliderGroups.push_back(asset::SpringBoneColliderGroupDesc{.Name = "Body", .ColliderIndices = {0u}});
    Desc.ColliderGroups.push_back(asset::SpringBoneColliderGroupDesc{.Name = "Hair", .ColliderIndices = {1u}});
    Desc.Springs.push_back(MakeHairSpring(1.0f, 1.0f, 0.5f));
    Desc.Springs[0].ColliderGroupIndices = {0u, 1u};
    for (asset::SpringBoneJointDesc& Joint : Desc.Springs[0].Joints) {
        Joint.Rigid = true;
    }
    asset::SpringBoneSpringDesc Ribbon{};
    Ribbon.Name = "Ribbon";
    Ribbon.Joints = {MakeSpringJoint("RibB", 1.0f, 0.0f, 0.5f, 0.0f), MakeSpringJoint("RibC", 1.0f, 0.0f, 0.5f, 0.0f)};
    Ribbon.ColliderGroupIndices.push_back(1u);
    Desc.Springs.push_back(Ribbon);

    SolverHarness Harness(Desc);
    REQUIRE(Harness.Rig.SimJoints.size() == 2u);
    const anim::SpringBoneSimJoint& Rod = Harness.Rig.SimJoints[0];
    REQUIRE(Rod.Locked);
    REQUIRE(Rod.DrivenColliderCount == 1u);
    CHECK(Harness.Rig.DrivenColliders[Rod.DrivenColliderBegin] == 1u);
    // A joint collides with a moving collider only once the joint driving it is solved: the rod skips its own one,
    // the ribbon (solved after the rod) keeps it.
    CHECK(Rod.ColliderRefCount == 1u);
    CHECK(Harness.Rig.SimJoints[1].ColliderRefCount == 1u);
    for (int Tick = 0; Tick < 10; ++Tick) {
        Harness.Tick();
    }
    CHECK(Harness.MaxDeviationFromRest() < 1e-5f);

    Harness.LocalPoses[RibAJoint].Translation.z += 0.08f;  // sphere centre 0.02 m from the middle of the rod
    Harness.Tick();
    const core::Vec3 Sphere = Harness.JointPos(RibAJoint) + core::Vec3{-0.1f, -0.125f, -0.2f};
    CHECK(DistanceToSegment(Sphere, Harness.JointPos(HairAJoint + 1u), Harness.JointPos(HairDJoint)) > 0.05f - 1e-3f);
    CHECK(glm::length(Harness.JointPos(HairDJoint) - Harness.RestPos(HairDJoint)) > 0.02f);
    REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    // The rod's collider rides the solved rod end, not its animated pose.
    const core::Vec3 Carried{Harness.Model[HairDJoint] * core::Vec4{0.4f, 0.35f, 0.1f, 1.0f}};
    CHECK(glm::length(Harness.State.ModelColliders[1].PointA - Carried) < 1e-4f);
    CHECK(
        glm::length(Carried - core::Vec3{Harness.RestModel[HairDJoint] * core::Vec4{0.4f, 0.35f, 0.1f, 1.0f}}) > 0.01f
    );
}

TEST_CASE("M8 SpringBone rigid joints swing with the joint above them", "[anim][springbone][m8]") {
    // HairB and HairC are rigid (MMD joints with no rotation range): HairA aims at HairD, and the three
    // bones stay a straight rod while sideways gravity swings it.
    asset::SpringBoneSetDesc Desc{};
    Desc.Springs.push_back(MakeHairSpring(0.05f, 0.0f, 0.4f));
    Desc.Springs[0].Joints[1].Rigid = true;
    Desc.Springs[0].Joints[2].Rigid = true;
    for (asset::SpringBoneJointDesc& Joint : Desc.Springs[0].Joints) {
        Joint.GravityPower = 2.0f;
        Joint.GravityDir = core::Vec3{1.0f, 0.0f, 0.0f};
    }
    SolverHarness Harness(Desc);
    REQUIRE(Harness.Rig.SimJoints.size() == 1u);
    CHECK(Harness.Rig.SimJoints[0].JointIndex == HairAJoint);
    CHECK(Harness.Rig.SimJoints[0].TailPathCount == 3u);
    CHECK(Harness.Rig.ChainCount == 1u);
    for (int Tick = 0; Tick < 120; ++Tick) {
        Harness.Tick();
        REQUIRE(Harness.MaxBoneLengthError() < 1e-5f);
    }
    // Swung far to +X ...
    CHECK(Harness.JointPos(HairDJoint).x - Harness.RestPos(HairDJoint).x > 0.2f);
    // ... as one straight rod: every rigid bone keeps its rest angle to the bone above it.
    const core::Vec3 RodDirection = glm::normalize(Harness.JointPos(HairDJoint) - Harness.JointPos(HairAJoint + 1u));
    for (usize Joint = HairAJoint + 1u; Joint < HairDJoint; ++Joint) {
        const core::Vec3 BoneDirection = glm::normalize(Harness.JointPos(Joint + 1u) - Harness.JointPos(Joint));
        CHECK(glm::dot(BoneDirection, RodDirection) > 0.99999f);
    }

    // A chain that is rigid all the way down is not simulated at all.
    asset::SpringBoneSetDesc AllRigid = Desc;
    for (asset::SpringBoneJointDesc& Joint : AllRigid.Springs[0].Joints) {
        Joint.Rigid = true;
    }
    SolverHarness Frozen(AllRigid);
    CHECK(Frozen.Rig.SimJoints.empty());
    CHECK(Frozen.Rig.ChainCount == 0u);
    Frozen.Tick();
    CHECK(Frozen.MaxDeviationFromRest() < 1e-6f);

    // A rigid run at the end of a chain with a virtual tail: the last swinging joint aims at that tail.
    asset::SpringBoneSetDesc VirtualEnd{};
    VirtualEnd.Springs.push_back(MakeHairSpring(0.05f, 2.0f, 0.4f));
    VirtualEnd.Springs[0].Joints[3].Rigid = true;
    VirtualEnd.Springs[0].EndTailLocalOffset = core::Vec3{0.0f, -0.1f, 0.0f};
    SolverHarness Tailed(VirtualEnd);
    REQUIRE(Tailed.Rig.SimJoints.size() == 3u);
    CHECK(Tailed.Rig.SimJoints[2].TailPathCount == 1u);
    CHECK(Tailed.Rig.SimJoints[2].VirtualTailLocal.y == Catch::Approx(-0.1f));
}

TEST_CASE("M6 SpringBone inertia clamp, teleport reset, and anim LOD catch-up", "[anim][springbone][m6]") {
    // Zero stiffness / gravity and full drag: after one tick the tail is exactly the world-anchored
    // previous tail re-projected onto the bone, which isolates the root-motion inertia handling.
    asset::SpringBoneSetDesc Desc{};
    Desc.Springs.push_back(MakeHairSpring(0.0f, 0.0f, 1.0f));

    const auto LateralLagAfterMove = [&](f32 ClampDistanceM, f64 MoveDistanceM) {
        SolverHarness Harness(Desc);
        Harness.Tuning.Substeps = 1u;
        Harness.Tuning.InertiaClampDistanceM = ClampDistanceM;
        Harness.Tick();
        Harness.Input.EntityWorldPos = core::WorldPos64{MoveDistanceM, 0.0, 0.0};
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 0u);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);
        // HairB (tail of HairA) lags behind in model space (-X) by at most the clamped distance.
        return Harness.RestPos(HairAJoint + 1u).x - Harness.JointPos(HairAJoint + 1u).x;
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
        SolverHarness Harness(Desc);
        Harness.Tick();
        Harness.Input.EntityWorldPos = core::WorldPos64{0.05, 0.0, 0.0};
        Harness.Tick();
        CHECK(Harness.MaxDeviationFromRest() > 0.01f);

        Harness.Input.EntityWorldPos = core::WorldPos64{500.0, 20.0, -300.0};
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 1u);
        CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
        CHECK(Harness.State.SimInitialized);

        // Explicit reset (ragdoll hand-off path) behaves the same.
        Harness.Input.EntityWorldPos = core::WorldPos64{500.04, 20.0, -300.0};
        Harness.Tick();
        CHECK(Harness.MaxDeviationFromRest() > 0.01f);
        anim::ResetSpringBoneSimulation(Harness.State);
        Harness.Tick();
        CHECK(Harness.State.ResetCount == 2u);
        CHECK(Harness.MaxDeviationFromRest() < 1e-6f);
    }

    SECTION("Sudden turns are clamped per tick") {
        SolverHarness Harness(Desc);
        Harness.Tuning.Substeps = 1u;
        Harness.Tuning.InertiaClampAngleDeg = 5.0f;
        Harness.Tick();
        Harness.Input.EntityWorldRot = glm::angleAxis(glm::radians(120.0f), core::Vec3{0.0f, 1.0f, 0.0f});
        Harness.Tick();
        // HairA sits 0.1 m behind the head: a 5 degree world-anchored lag moves its tail ~0.9 cm,
        // whereas an unclamped 120 degree snap would move it ~17 cm.
        const f32 Lag = glm::length(Harness.JointPos(HairAJoint + 1u) - Harness.RestPos(HairAJoint + 1u));
        CHECK(Lag > 0.002f);
        CHECK(Lag < 0.02f);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);
    }

    SECTION("Throttled evaluations catch up with a bounded number of substeps") {
        SolverHarness Harness(Desc);
        Harness.Tuning.Substeps = 2u;
        Harness.Tuning.MaxCatchUpTicks = 4u;
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 2u);

        Harness.Input.DeltaSeconds = 4.0f / 60.0f;  // quarter-rate anim LOD
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 8u);

        Harness.Input.DeltaSeconds = 30.0f / 60.0f;  // long hitch
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 8u);
        CHECK(Harness.MaxBoneLengthError() < 1e-5f);

        // Zero-dt (paused) evaluation holds the current swing without simulating.
        Harness.Input.DeltaSeconds = 1.0f / 60.0f;
        Harness.Input.EntityWorldPos = core::WorldPos64{0.04, 0.0, 0.0};
        Harness.Tick();
        const core::Vec3 SwungPos = Harness.JointPos(HairDJoint);
        CHECK(Harness.MaxDeviationFromRest() > 0.01f);
        Harness.Input.DeltaSeconds = 0.0f;
        Harness.Tick();
        CHECK(Harness.State.LastSubsteps == 0u);
        CHECK(glm::length(Harness.JointPos(HairDJoint) - SwungPos) < 1e-6f);
    }
}

TEST_CASE("M7 SpringBone zero-dt evaluations never change later ticks", "[anim][springbone][m7]") {
    // Offscreen capture and paused frames evaluate the pose with dt = 0. Those evaluations must be
    // read-only, otherwise capturing a frame changes the swing of every following frame.
    asset::SpringBoneSetDesc Desc{};
    Desc.Springs.push_back(MakeHairSpring(0.2f, 0.5f, 0.1f));

    SolverHarness Plain(Desc);
    SolverHarness Captured(Desc);
    for (int Frame = 0; Frame < 30; ++Frame) {
        const core::WorldPos64 Pos{0.01 * static_cast<f64>(Frame), 0.0, 0.0};
        Plain.Input.EntityWorldPos = Pos;
        Captured.Input.EntityWorldPos = Pos;
        if (Frame % 3 == 0) {
            Captured.Input.DeltaSeconds = 0.0f;
            Captured.Tick();
            Captured.Input.DeltaSeconds = 1.0f / 60.0f;
        }
        Plain.Tick();
        Captured.Tick();
        for (usize Idx = 0; Idx < Plain.Skeleton.Joints.size(); ++Idx) {
            INFO("frame " << Frame << " joint " << Idx);
            CHECK(glm::length(Plain.JointPos(Idx) - Captured.JointPos(Idx)) == 0.0f);
        }
    }
    CHECK(Plain.MaxDeviationFromRest() > 0.001f);

    // Re-evaluating the same pose with dt = 0 (paused frame, capture after the last tick) reproduces
    // the last tick's matrices bit for bit.
    const std::vector<core::Mat4> TickModel = Plain.Model;
    Plain.Input.DeltaSeconds = 0.0f;
    Plain.Tick();
    CHECK(std::memcmp(TickModel.data(), Plain.Model.data(), TickModel.size() * sizeof(core::Mat4)) == 0);

    // A zero-dt evaluation before the first tick must not initialize the simulation either.
    SolverHarness Early(Desc);
    Early.Input.DeltaSeconds = 0.0f;
    Early.Tick();
    CHECK_FALSE(Early.State.SimInitialized);
}

TEST_CASE(
    "M6 SpringBoneTuningStore load, patch, validation, and shipped config defaults",
    "[anim][springbone][tuning][m6]"
) {
    anim::SpringBoneTuningStore Store;
    const anim::SpringBoneTuningParams Defaults{};
    const u64 InitialRevision = Store.GetRevision();

    // The shipped JSON mirrors the built-in defaults (no balance constants hidden in C++).
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = GetContentDirectory().string()}));
    REQUIRE(Store.LoadFromFile(Vfs, "engine://config/humanoid_springbone.springbone.json"));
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
    CHECK(Loaded.InertiaClampDistanceM == Defaults.InertiaClampDistanceM);
    CHECK(Loaded.InertiaClampAngleDeg == Defaults.InertiaClampAngleDeg);
    CHECK(Loaded.TeleportResetDistanceM == Defaults.TeleportResetDistanceM);
    CHECK(Loaded.MaxTailSpeedMps == Defaults.MaxTailSpeedMps);
    CHECK(Loaded.Wind.Direction == Defaults.Wind.Direction);
    CHECK(Loaded.Wind.Strength == Defaults.Wind.Strength);
    CHECK(Loaded.Wind.GustAmplitude == Defaults.Wind.GustAmplitude);
    CHECK(Loaded.Wind.GustFrequencyHz == Defaults.Wind.GustFrequencyHz);
    CHECK(Loaded.Wind.SpatialPhasePerMeter == Defaults.Wind.SpatialPhasePerMeter);
    Vfs.Shutdown();

    // Merge-patch keeps untouched fields.
    std::string Error;
    REQUIRE(Store.PatchFromJson(
        nlohmann::json{{"solver", {{"substeps", 4}}}, {"wind", {{"strength", 0.8}, {"direction", {0.0, 0.0, -1.0}}}}},
        Error
    ));
    CHECK(Store.GetRevision() == InitialRevision + 2u);
    CHECK(Store.GetParams().Substeps == 4u);
    CHECK(Store.GetParams().Wind.Strength == Catch::Approx(0.8f));
    CHECK(Store.GetParams().Wind.Direction.z == Catch::Approx(-1.0f));
    CHECK(Store.GetParams().Wind.GustAmplitude == Defaults.Wind.GustAmplitude);
    CHECK(Store.GetParams().CollisionIterations == Defaults.CollisionIterations);

    // Invalid patches are rejected atomically.
    CHECK_FALSE(Store.PatchFromJson(nlohmann::json{{"solver", {{"substeps", "many"}}}}, Error));
    CHECK_FALSE(Error.empty());
    CHECK_FALSE(Store.PatchFromJson(nlohmann::json{{"wind", {{"direction", {1.0, 2.0}}}}}, Error));
    CHECK_FALSE(Store.PatchFromJson(nlohmann::json{{"inertia", 3}}, Error));
    CHECK_FALSE(Store.PatchFromJson(nlohmann::json::array(), Error));
    CHECK(Store.GetRevision() == InitialRevision + 2u);
    CHECK(Store.GetParams().Substeps == 4u);

    // Out-of-range values are clamped to safe solver limits.
    REQUIRE(Store.PatchFromJson(nlohmann::json{{"solver", {{"substeps", 999}, {"collision_iterations", -3}}}}, Error));
    CHECK(Store.GetParams().Substeps == 8u);
    CHECK(Store.GetParams().CollisionIterations == 0u);

    // Inspect() -> LoadFromJsonString() round trip.
    const nlohmann::json Inspected = Store.Inspect();
    CHECK(Inspected["revision"] == Store.GetRevision());
    CHECK(Inspected["wind"]["strength"].get<f32>() == Catch::Approx(0.8f));
    anim::SpringBoneTuningStore Copy;
    REQUIRE(Copy.LoadFromJsonString(Inspected.dump()));
    CHECK(Copy.GetParams().Substeps == 8u);
    CHECK(Copy.GetParams().Wind.Direction.z == Catch::Approx(-1.0f));
    CHECK_FALSE(Copy.LoadFromJsonString("[1, 2, 3]"));
    CHECK_FALSE(Copy.LoadFromJsonString("{ not json"));

    Store.ResetDefaults();
    CHECK(Store.GetParams().Substeps == Defaults.Substeps);
}

TEST_CASE(
    "M6 SpringBone 'springbone' tuning domain: Runtime registration, Agent tuning.patch, and Hot Reload",
    "[anim][springbone][tuning][agent][hotreload][m6]"
) {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const std::filesystem::path TempContent = plana::test::MakeUniqueTempPath("plana_m6_springbone_hotreload");
    std::error_code Ec;
    std::filesystem::remove_all(TempContent, Ec);
    std::filesystem::create_directories(TempContent / "config", Ec);
    const std::filesystem::path ConfigPath = TempContent / "config" / "humanoid_springbone.springbone.json";

    const auto WriteConfig = [&](const nlohmann::json& Root) {
        std::ofstream Out(ConfigPath, std::ios::binary | std::ios::trunc);
        Out << Root.dump(2) << "\n";
    };
    WriteConfig(nlohmann::json{{"schema_version", 1}, {"solver", {{"substeps", 3}}}, {"wind", {{"strength", 0.33}}}});

    runtime::Runtime Engine;
    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m6-springbone-tuning";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Disabled;
    Cfg.ContentRootDirectory = TempContent.generic_string();
    Cfg.EnableHotReload = true;
    REQUIRE(Engine.Initialize(Cfg));

    // 1. Domain registered and the declarative config was loaded at startup.
    REQUIRE(Engine.GetTuningRegistry().HasDomain("springbone"));
    const world::TuningDomainEntry* Domain = Engine.GetTuningRegistry().Find("springbone");
    REQUIRE(Domain != nullptr);
    CHECK(Domain->ConfigPath == "engine://config/humanoid_springbone.springbone.json");
    const anim::SpringBoneTuningStore& Store = Engine.GetAnimation().GetSpringBoneTuning();
    CHECK(Store.GetParams().Substeps == 3u);
    CHECK(Store.GetParams().Wind.Strength == Catch::Approx(0.33f));

    // 2. Agent JSON-RPC tuning.patch / tuning.get go through the TuningDomainRegistry.
    agent::AgentDispatcher Dispatcher(Engine);
    const u64 RevisionBeforePatch = Store.GetRevision();
    const nlohmann::json GoodPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "tuning.patch"},
        {"params",
         {{"domain", "springbone"}, {"wind", {{"gust_amplitude", 0.6}}}, {"multipliers", {{"stiffness", 1.5}}}}},
    });
    REQUIRE(GoodPatch.contains("result"));
    CHECK(Store.GetParams().Wind.GustAmplitude == Catch::Approx(0.6f));
    CHECK(Store.GetParams().StiffnessScale == Catch::Approx(1.5f));
    CHECK(Store.GetParams().Substeps == 3u);
    CHECK(Store.GetRevision() == RevisionBeforePatch + 1u);

    const nlohmann::json BadPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tuning.patch"},
        {"params", {{"domain", "springbone"}, {"wind", {{"strength", "gale"}}}}},
    });
    CHECK(BadPatch.contains("error"));
    CHECK(Store.GetRevision() == RevisionBeforePatch + 1u);

    const nlohmann::json GetResp = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tuning.get"},
        {"params", {{"domain", "springbone"}}},
    });
    REQUIRE(GetResp.contains("result"));
    CHECK(GetResp["result"].dump().find("gust_amplitude") != std::string::npos);

    CHECK(Engine.GetAnimation().Inspect()["spring_bones"]["tuning_revision"] == Store.GetRevision());

    // 3. Editing the file on disk is applied without restart.
    const u64 RevisionBeforeReload = Store.GetRevision();
    WriteConfig(
        nlohmann::json{
            {"schema_version", 1},
            {"enabled", true},
            {"solver", {{"substeps", 5}, {"collision_iterations", 3}}},
            {"wind", {{"strength", 0.91}, {"direction", {0.0, 0.0, 1.0}}}},
            {"inertia", {{"teleport_reset_distance_m", 7.5}}},
        }
    );
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetStats().HotReloadEventsApplied >= 1u);
    CHECK(Store.GetRevision() > RevisionBeforeReload);
    CHECK(Store.GetParams().Substeps == 5u);
    CHECK(Store.GetParams().CollisionIterations == 3u);
    CHECK(Store.GetParams().Wind.Strength == Catch::Approx(0.91f));
    CHECK(Store.GetParams().Wind.Direction.z == Catch::Approx(1.0f));
    CHECK(Store.GetParams().TeleportResetDistanceM == Catch::Approx(7.5f));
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
    std::filesystem::remove_all(TempContent, Ec);
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE(
    "M6 SpringBoneComponent is opt-in: M5 showcase pose unchanged unless a scene adds the component",
    "[anim][springbone][scene][m6]"
) {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    enum class Variant : u8 {
        SceneAsAuthored,
        ComponentEnabled,
        ComponentDisabled,
    };

    constexpr int FrameCount = 90;
    const auto RunVariant = [&](Variant Mode, nlohmann::json& OutAnimInspect, nlohmann::json& OutEntityInspect) {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeM5SceneConfig("plana-m6-springbone-optin", 2u)));
        world::World& W = Engine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        // The committed M5 scene must not opt in on its own.
        REQUIRE(W.TryGet<anim::SpringBoneComponent>(Hero) == nullptr);
        if (Mode != Variant::SceneAsAuthored) {
            auto& Spring = W.AddOrReplace<anim::SpringBoneComponent>(Hero);
            Spring.Enabled = (Mode == Variant::ComponentEnabled);
        }
        for (int Frame = 0; Frame < FrameCount; ++Frame) {
            REQUIRE(Engine.StepFrame());
        }
        OutAnimInspect = Engine.GetAnimation().Inspect();
        OutEntityInspect = Engine.GetAnimation().InspectEntity(W, Hero);
        const u64 Hash = HashSkinningPalettes(Engine);
        Engine.Shutdown();
        return Hash;
    };

    nlohmann::json BaseAnim;
    nlohmann::json BaseEntity;
    const u64 BaseHash = RunVariant(Variant::SceneAsAuthored, BaseAnim, BaseEntity);
    CHECK(BaseAnim["spring_bones"]["last_simulated_entities"] == 0u);
    CHECK(BaseAnim["spring_bones"]["last_simulated_joints"] == 0u);
    CHECK(BaseEntity["spring_bones"]["has_component"] == false);
    CHECK(BaseEntity["spring_bones"]["enabled"] == false);
    CHECK(BaseEntity["spring_bones"]["joint_count"] == 0u);
    CHECK(BaseEntity["spring_bones"]["avatar_spring_count"].get<u32>() >= 10u);

    nlohmann::json OnAnim;
    nlohmann::json OnEntity;
    const u64 OnHash = RunVariant(Variant::ComponentEnabled, OnAnim, OnEntity);
    CHECK(OnAnim["spring_bones"]["last_simulated_entities"] == 1u);
    CHECK(OnAnim["spring_bones"]["last_simulated_joints"].get<u32>() >= 30u);
    CHECK(OnAnim["spring_bones"]["last_joints_over_budget"] == 0u);
    CHECK(OnEntity["spring_bones"]["enabled"] == true);
    CHECK(OnEntity["spring_bones"]["simulating"] == true);
    CHECK(OnEntity["spring_bones"]["chain_count"].get<u32>() >= 10u);
    CHECK(OnEntity["spring_bones"]["joint_count"].get<u32>() >= 30u);
    CHECK(OnEntity["spring_bones"]["collider_count"] == 22u);
    CHECK(OnEntity["spring_bones"]["last_substeps"].get<u32>() >= 1u);
    CHECK(OnEntity["spring_bones"].contains("tuning_revision"));
    CHECK(OnHash != BaseHash);  // hair / cloth actually moved (default wind + gravity)

    nlohmann::json OffAnim;
    nlohmann::json OffEntity;
    const u64 OffHash = RunVariant(Variant::ComponentDisabled, OffAnim, OffEntity);
    CHECK(OffAnim["spring_bones"]["last_simulated_entities"] == 0u);
    CHECK(OffEntity["spring_bones"]["has_component"] == true);
    CHECK(OffEntity["spring_bones"]["enabled"] == false);
    CHECK(OffHash == BaseHash);  // bit-identical palettes to the untouched M5 scene

    // Scene opt-in JSON shape (what a .scene.json entity must carry).
    world::World Authoring(0x5B0BULL);
    anim::AnimationSystem::RegisterComponents(Authoring);
    const world::EntityId Ent = Authoring.CreateEntity("SpringAuthored");
    auto& Spring = Authoring.AddOrReplace<anim::SpringBoneComponent>(Ent);
    Spring.WindScale = 1.5f;
    Spring.StiffnessScale = 0.8f;
    Spring.GravityScale = 1.2f;
    Spring.DragScale = 0.9f;
    const nlohmann::json Saved = world::SceneSerializer::SaveToJson(Authoring);
    REQUIRE(Saved["entities"].size() == 1u);
    const nlohmann::json& SpringJson = Saved["entities"][0]["components"]["SpringBone"];
    CHECK(SpringJson["enabled"] == true);
    CHECK(SpringJson["wind_scale"].get<f32>() == Catch::Approx(1.5f));
    CHECK(SpringJson["stiffness_scale"].get<f32>() == Catch::Approx(0.8f));
    CHECK(SpringJson["gravity_scale"].get<f32>() == Catch::Approx(1.2f));
    CHECK(SpringJson["drag_scale"].get<f32>() == Catch::Approx(0.9f));

    world::World Reloaded(0x5B0BULL);
    anim::AnimationSystem::RegisterComponents(Reloaded);
    std::string LoadError;
    REQUIRE(world::SceneSerializer::LoadFromJson(Reloaded, Saved, LoadError));
    const world::EntityId ReloadedEnt = Reloaded.FindEntityByName("SpringAuthored");
    REQUIRE(ReloadedEnt.IsValid());
    const auto* ReloadedSpring = Reloaded.TryGet<anim::SpringBoneComponent>(ReloadedEnt);
    REQUIRE(ReloadedSpring != nullptr);
    CHECK(ReloadedSpring->WindScale == Catch::Approx(1.5f));
    CHECK(ReloadedSpring->Enabled);

    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE(
    "M6 Exit Gate: 1000-frame multithreaded headless deterministic SpringBone + wind + collider replay "
    "(0.0 error)",
    "[anim][springbone][determinism][m6]"
) {
    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    constexpr usize FrameCount = 1000u;
    constexpr int ExtraDancers = 7;

    const auto RunScenario = [&](const char* InstanceName,
                                 u32 WorkerThreads,
                                 runtime::Runtime& OutEngine,
                                 std::vector<u64>& OutFrameHashes,
                                 u32& OutMaxSimulatedJoints) {
        REQUIRE(OutEngine.Initialize(MakeM5SceneConfig(InstanceName, WorkerThreads)));

        // Gusty cross wind so every chain keeps moving and pressing against its body colliders.
        std::string PatchError;
        REQUIRE(OutEngine.GetAnimation().GetSpringBoneTuning().PatchFromJson(
            nlohmann::json{
                {"solver", {{"substeps", 3}, {"collision_iterations", 2}}},
                {"wind",
                 {{"direction", {0.7, -0.15, -1.0}},
                  {"strength", 0.55},
                  {"gust_amplitude", 0.9},
                  {"gust_frequency_hz", 0.8},
                  {"spatial_phase_per_m", 1.9}}},
            },
            PatchError
        ));

        physics::RagdollTuningStore& RagStore = OutEngine.GetPhysics().GetRagdollTuning();
        physics::RagdollTuningParams DetHeroProf = RagStore.GetProfile("default");
        DetHeroProf.MinActiveDurationSec = 0.45f;
        DetHeroProf.SettleRequiredDurationSec = 0.35f;
        DetHeroProf.GetUpDurationSec = 0.55f;
        RagStore.SetProfile("det_hero", DetHeroProf);

        world::World& W = OutEngine.GetWorld();
        const world::EntityId Hero = W.FindEntityByName("VrmHeroine");
        REQUIRE(Hero.IsValid());
        W.AddOrReplace<anim::SpringBoneComponent>(Hero);

        // Extra VRoid characters (>= 4 anim work items => JobSystem::ParallelFor path) on scripted
        // kinematic circling / spinning paths with per-entity SpringBone multipliers.
        std::vector<world::EntityId> Dancers;
        for (int Idx = 0; Idx < ExtraDancers; ++Idx) {
            const world::EntityId Ent = W.CreateEntity("SpringDancer_" + std::to_string(Idx));
            auto& Transform = W.AddOrReplace<world::TransformComponent>(Ent);
            Transform.Position = core::WorldPos64{12.0 + 3.0 * static_cast<f64>(Idx), 0.0, -20.0};
            auto& SkelMesh = W.AddOrReplace<anim::SkeletalMeshComponent>(Ent);
            SkelMesh.MeshAssetPath = "vroid_sample_a";
            SkelMesh.SkeletonAssetPath = "vroid_sample_a/skeleton";
            SkelMesh.AvatarAssetPath = "vroid_sample_a/avatar";
            auto& Animator = W.AddOrReplace<anim::AnimatorComponent>(Ent);
            Animator.Mode = anim::AnimPlaybackMode::AnimGraph;
            Animator.AnimGraphProfile = "default";
            Animator.LocalMoveVelocity = core::Vec2{0.0f, 1.2f + 0.6f * static_cast<f32>(Idx)};
            Animator.LocomotionSpeedMps = 1.2f + 0.6f * static_cast<f32>(Idx);
            Animator.CurrentTimeSeconds = 0.11f * static_cast<f32>(Idx);
            auto& Spring = W.AddOrReplace<anim::SpringBoneComponent>(Ent);
            Spring.WindScale = 0.5f + 0.25f * static_cast<f32>(Idx);
            Spring.StiffnessScale = 0.6f + 0.1f * static_cast<f32>(Idx);
            Spring.GravityScale = 1.0f + 0.2f * static_cast<f32>(Idx);
            Spring.DragScale = 0.8f + 0.05f * static_cast<f32>(Idx);
            Dancers.push_back(Ent);
        }

        OutFrameHashes.clear();
        OutFrameHashes.reserve(FrameCount);
        OutMaxSimulatedJoints = 0;
        for (usize Tick = 0; Tick < FrameCount; ++Tick) {
            // Player character: run, strafe, turn, jump, sprint (drives CharacterController + animgraph).
            platform::InputFrame Frame{};
            Frame.Tick = Tick;
            Frame.DeltaSeconds = 1.0f / 60.0f;
            if (Tick < 200u) {
                Frame.MoveAxis = core::Vec2{0.75f, 0.85f};
                Frame.LookDelta = core::Vec2{0.35f, 0.0f};
            } else if (Tick < 420u) {
                Frame.MoveAxis = core::Vec2{-0.65f, -0.80f};
                Frame.LookDelta = core::Vec2{-0.5f, 0.0f};
                if (Tick == 260u) {
                    Frame.SetButtonDown(platform::InputButton::Jump, true);
                }
            } else if (Tick >= 700u) {
                Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
                Frame.LookDelta = core::Vec2{0.6f, 0.0f};
                Frame.SetButtonDown(platform::InputButton::Sprint, true);
            }

            if (Tick == 450u) {
                // Ragdoll hand-off: spring state must reset and resume deterministically after get-up.
                auto* HeroRag = W.TryGet<physics::RagdollComponent>(Hero);
                REQUIRE(HeroRag != nullptr);
                HeroRag->TuningProfile = "det_hero";
                HeroRag->TriggerRequested = true;
                HeroRag->PendingImpulseNs = core::Vec3{150.0f, 90.0f, 240.0f};
            }

            for (usize Idx = 0; Idx < Dancers.size(); ++Idx) {
                auto* Transform = W.TryGet<world::TransformComponent>(Dancers[Idx]);
                REQUIRE(Transform != nullptr);
                const f64 Time = static_cast<f64>(Tick) / 60.0;
                const f64 Radius = 1.5 + 0.4 * static_cast<f64>(Idx);
                const f64 Angle = Time * (0.9 + 0.35 * static_cast<f64>(Idx));
                core::WorldPos64 Pos{
                    12.0 + 3.0 * static_cast<f64>(Idx) + Radius * std::cos(Angle),
                    0.0,
                    -20.0 + Radius * std::sin(Angle),
                };
                if (Idx == 2u && Tick >= 500u) {
                    Pos.X += 250.0;  // teleport (state reset path)
                }
                if (Idx == 3u && (Tick % 97u) == 0u) {
                    Pos.Z += 0.6;  // sub-teleport hitch (inertia clamp path)
                }
                Transform->Position = Pos;
                Transform->Rotation = glm::angleAxis(static_cast<f32>(-Angle), core::Vec3{0.0f, 1.0f, 0.0f});
                if (Idx == 5u) {
                    auto* Spring = W.TryGet<anim::SpringBoneComponent>(Dancers[Idx]);
                    Spring->Enabled = ((Tick / 150u) % 2u) == 0u;  // live toggling
                }
            }

            OutEngine.GetPlatform().InjectInput(Frame);
            REQUIRE(OutEngine.StepFrame());
            OutFrameHashes.push_back(HashSkinningPalettes(OutEngine));
            OutMaxSimulatedJoints = std::max(
                OutMaxSimulatedJoints,
                OutEngine.GetAnimation().Inspect()["spring_bones"]["last_simulated_joints"].get<u32>()
            );
        }
    };

    runtime::Runtime EngineA;
    runtime::Runtime EngineB;
    std::vector<u64> HashesA;
    std::vector<u64> HashesB;
    u32 MaxJointsA = 0;
    u32 MaxJointsB = 0;
    RunScenario("plana-m6-springbone-det-1T", 1u, EngineA, HashesA, MaxJointsA);
    RunScenario("plana-m6-springbone-det-4T", 4u, EngineB, HashesB, MaxJointsB);

    // The scenario really exercised the solver: 8 simulated characters, resets, and moving hair.
    CHECK(MaxJointsA >= 8u * 30u);
    CHECK(MaxJointsA == MaxJointsB);
    const world::World& WorldA = EngineA.GetWorld();
    const world::World& WorldB = EngineB.GetWorld();
    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    const nlohmann::json HeroSpring = EngineA.GetAnimation().InspectEntity(WorldA, HeroA)["spring_bones"];
    CHECK(HeroSpring["simulating"] == true);
    CHECK(HeroSpring["reset_count"].get<u32>() >= 1u);  // ragdoll hand-off
    const nlohmann::json TeleportedSpring =
        EngineA.GetAnimation().InspectEntity(WorldA, WorldA.FindEntityByName("SpringDancer_2"))["spring_bones"];
    CHECK(TeleportedSpring["reset_count"].get<u32>() >= 1u);  // teleport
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
    f64 MaxPosError = 0.0;
    f32 MaxSkinError = 0.0f;
    f32 MaxModelError = 0.0f;
    usize ComparedPalettes = 0;
    for (usize Idx = 0; Idx < EntitiesA.size(); ++Idx) {
        REQUIRE(EntitiesA[Idx] == EntitiesB[Idx]);
        const auto* TransformA = WorldA.TryGet<world::TransformComponent>(EntitiesA[Idx]);
        const auto* TransformB = WorldB.TryGet<world::TransformComponent>(EntitiesB[Idx]);
        if (TransformA != nullptr && TransformB != nullptr) {
            MaxPosError = std::max(MaxPosError, std::abs(TransformA->Position.X - TransformB->Position.X));
            MaxPosError = std::max(MaxPosError, std::abs(TransformA->Position.Y - TransformB->Position.Y));
            MaxPosError = std::max(MaxPosError, std::abs(TransformA->Position.Z - TransformB->Position.Z));
        }
        const auto SkinA = EngineA.GetAnimation().FindSkinningPalette(EntitiesA[Idx]);
        const auto SkinB = EngineB.GetAnimation().FindSkinningPalette(EntitiesB[Idx]);
        const auto ModelA = EngineA.GetAnimation().FindModelSpaceMatrices(EntitiesA[Idx]);
        const auto ModelB = EngineB.GetAnimation().FindModelSpaceMatrices(EntitiesB[Idx]);
        REQUIRE(SkinA.size() == SkinB.size());
        REQUIRE(ModelA.size() == ModelB.size());
        ComparedPalettes += SkinA.empty() ? 0u : 1u;
        for (usize JIdx = 0; JIdx < SkinA.size(); ++JIdx) {
            for (int Col = 0; Col < 4; ++Col) {
                for (int Row = 0; Row < 4; ++Row) {
                    MaxSkinError = std::max(MaxSkinError, std::abs(SkinA[JIdx][Col][Row] - SkinB[JIdx][Col][Row]));
                    MaxModelError = std::max(MaxModelError, std::abs(ModelA[JIdx][Col][Row] - ModelB[JIdx][Col][Row]));
                    REQUIRE(std::isfinite(SkinA[JIdx][Col][Row]));
                }
            }
        }
    }
    CHECK(ComparedPalettes >= 8u);
    CHECK(MaxPosError == 0.0);
    CHECK(MaxSkinError == 0.0f);
    CHECK(MaxModelError == 0.0f);

    EngineA.Shutdown();
    EngineB.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}
