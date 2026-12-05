#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <string>
#include <unordered_map>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#endif

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

struct ScopedTemporaryDirectory {
    std::filesystem::path Path;

    explicit ScopedTemporaryDirectory(const std::string& Name)
        : Path(plana::test::MakeUniqueTemporaryPath(Name)) {
        std::error_code Ec;
        std::filesystem::remove_all(Path, Ec);
        std::filesystem::create_directories(Path, Ec);
    }

    ~ScopedTemporaryDirectory() {
        try {
            std::error_code Ec;
            std::filesystem::remove_all(Path, Ec);
        } catch (...) {
            std::fputs("[WARN][Test] Failed to clean ScopedTemporaryDirectory\n", stderr);
        }
    }
};

#if defined(PLANA_HAS_COOKER)
void AppendAligned(std::vector<plana::u8>& Buffer, const void* Data, plana::usize ByteCount, plana::u8 PaddingByte) {
    const plana::usize Offset = Buffer.size();
    Buffer.resize(Offset + ByteCount);
    if (ByteCount > 0u) {
        std::memcpy(Buffer.data() + Offset, Data, ByteCount);
    }
    while ((Buffer.size() % 4u) != 0u) {
        Buffer.push_back(PaddingByte);
    }
}

// Builds a minimal binary GLB (.vrm) exercising VRM 0.x extensions.VRM:
// - 17 humanoid bones authored facing -Z (VRM 0.x convention: LeftUpperArm on -X, nose -Z)
// - VRM/MToon materialProperties
// - blendShapeMaster with "Joy" preset bound to morph target 0 (sparse morph stream)
// - animation "FaceSmilePulse" with a morph `weights` channel on the mesh node
// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
[[nodiscard]] std::vector<plana::u8> BuildSyntheticVrm0Glb() {
    using namespace plana;

    struct BoneDefinition {
        const char* Vrm0BoneName;
        const char* NodeName;
        int ParentIndex;
        std::array<f32, 3> LocalTranslation;
    };

    // Authored in VRM 0.x -Z forward space: character faces -Z, so character's left arm extends
    // along -X and character's right arm extends along +X!
    constexpr std::array<BoneDefinition, 17> AllBones = {{
        {.Vrm0BoneName = "hips",
         .NodeName = "J_Bip_C_Hips",
         .ParentIndex = -1,
         .LocalTranslation = {0.0f, 0.92f, 0.0f}},
        {.Vrm0BoneName = "spine",
         .NodeName = "J_Bip_C_Spine",
         .ParentIndex = 0,
         .LocalTranslation = {0.0f, 0.12f, 0.0f}},
        {.Vrm0BoneName = "chest",
         .NodeName = "J_Bip_C_Chest",
         .ParentIndex = 1,
         .LocalTranslation = {0.0f, 0.16f, 0.0f}},
        {.Vrm0BoneName = "neck", .NodeName = "J_Bip_C_Neck", .ParentIndex = 2, .LocalTranslation = {0.0f, 0.22f, 0.0f}},
        {.Vrm0BoneName = "head",
         .NodeName = "J_Bip_C_Head",
         .ParentIndex = 3,
         .LocalTranslation = {0.0f, 0.10f, -0.02f}},
        {.Vrm0BoneName = "leftUpperArm",
         .NodeName = "J_Bip_L_UpperArm",
         .ParentIndex = 2,
         .LocalTranslation = {-0.18f, 0.18f, 0.0f}},
        {.Vrm0BoneName = "leftLowerArm",
         .NodeName = "J_Bip_L_LowerArm",
         .ParentIndex = 5,
         .LocalTranslation = {-0.26f, 0.0f, 0.0f}},
        {.Vrm0BoneName = "leftHand",
         .NodeName = "J_Bip_L_Hand",
         .ParentIndex = 6,
         .LocalTranslation = {-0.24f, 0.0f, 0.0f}},
        {.Vrm0BoneName = "rightUpperArm",
         .NodeName = "J_Bip_R_UpperArm",
         .ParentIndex = 2,
         .LocalTranslation = {0.18f, 0.18f, 0.0f}},
        {.Vrm0BoneName = "rightLowerArm",
         .NodeName = "J_Bip_R_LowerArm",
         .ParentIndex = 8,
         .LocalTranslation = {0.26f, 0.0f, 0.0f}},
        {.Vrm0BoneName = "rightHand",
         .NodeName = "J_Bip_R_Hand",
         .ParentIndex = 9,
         .LocalTranslation = {0.24f, 0.0f, 0.0f}},
        {.Vrm0BoneName = "leftUpperLeg",
         .NodeName = "J_Bip_L_UpperLeg",
         .ParentIndex = 0,
         .LocalTranslation = {-0.10f, -0.04f, 0.0f}},
        {.Vrm0BoneName = "leftLowerLeg",
         .NodeName = "J_Bip_L_LowerLeg",
         .ParentIndex = 11,
         .LocalTranslation = {0.0f, -0.42f, 0.0f}},
        {.Vrm0BoneName = "leftFoot",
         .NodeName = "J_Bip_L_Foot",
         .ParentIndex = 12,
         .LocalTranslation = {0.0f, -0.42f, -0.04f}},
        {.Vrm0BoneName = "rightUpperLeg",
         .NodeName = "J_Bip_R_UpperLeg",
         .ParentIndex = 0,
         .LocalTranslation = {0.10f, -0.04f, 0.0f}},
        {.Vrm0BoneName = "rightLowerLeg",
         .NodeName = "J_Bip_R_LowerLeg",
         .ParentIndex = 14,
         .LocalTranslation = {0.0f, -0.42f, 0.0f}},
        {.Vrm0BoneName = "rightFoot",
         .NodeName = "J_Bip_R_Foot",
         .ParentIndex = 15,
         .LocalTranslation = {0.0f, -0.42f, -0.04f}},
    }};

    const usize JointCount = AllBones.size();  // 17 joints (nodes 0..16), mesh node = 17

    // Compute world bind translations for inverseBindMatrices.
    std::vector<core::Vec3> WorldPosition(JointCount, core::Vec3{0.0f});
    std::vector<core::Mat4> InverseBind(JointCount, core::Mat4{1.0f});
    for (usize Index = 0; Index < JointCount; ++Index) {
        const core::Vec3 Local{
            AllBones[Index].LocalTranslation[0],
            AllBones[Index].LocalTranslation[1],
            AllBones[Index].LocalTranslation[2]
        };
        const int Parent = AllBones[Index].ParentIndex;
        WorldPosition[Index] = (Parent >= 0) ? (WorldPosition[static_cast<usize>(Parent)] + Local) : Local;
        InverseBind[Index] = glm::translate(core::Mat4{1.0f}, -WorldPosition[Index]);
    }

    // Simple 4-vertex quad on head facing -Z with 1 sparse morph target ("FaceSmile").
    const std::array<f32, 12> Positions = {
        -0.10f,
        1.50f,
        -0.12f,  // v0
        0.10f,
        1.50f,
        -0.12f,  // v1
        0.10f,
        1.70f,
        -0.12f,  // v2
        -0.10f,
        1.70f,
        -0.12f,  // v3
    };
    const std::array<f32, 12> Normals = {
        0.0f,
        0.0f,
        -1.0f,
        0.0f,
        0.0f,
        -1.0f,
        0.0f,
        0.0f,
        -1.0f,
        0.0f,
        0.0f,
        -1.0f,
    };
    const std::array<u16, 16> Joints0 = {
        4,
        0,
        0,
        0,
        4,
        0,
        0,
        0,
        4,
        0,
        0,
        0,
        4,
        0,
        0,
        0,
    };
    const std::array<f32, 16> Weights0 = {
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
        1.0f,
        0.0f,
        0.0f,
        0.0f,
    };
    const std::array<u16, 6> Indices = {0, 1, 2, 0, 2, 3};

    // Sparse morph target: 2 modified vertices (indices 0 and 1).
    const std::array<u16, 2> SparseIndices = {0u, 1u};
    const std::array<f32, 6> SparseDeltaPosition = {-0.02f, 0.03f, -0.01f, 0.02f, 0.03f, -0.01f};

    // Morph weight animation: the one target goes 0 -> 1 -> 0 over 1 second.
    const std::array<f32, 3> MorphKeyTimes = {0.0f, 0.5f, 1.0f};
    const std::array<f32, 3> MorphKeyWeights = {0.0f, 1.0f, 0.0f};

    std::vector<u8> BinaryChunk;
    struct Slice {
        usize Offset = 0;
        usize Length = 0;
    };
    const auto PushSlice = [&](const void* Ptr, usize Bytes) -> Slice {
        const usize Off = BinaryChunk.size();
        AppendAligned(BinaryChunk, Ptr, Bytes, 0u);
        return Slice{.Offset = Off, .Length = Bytes};
    };

    const Slice PositionSlice = PushSlice(Positions.data(), sizeof(Positions));
    const Slice NormalSlice = PushSlice(Normals.data(), sizeof(Normals));
    const Slice JointSlice = PushSlice(Joints0.data(), sizeof(Joints0));
    const Slice WeightSlice = PushSlice(Weights0.data(), sizeof(Weights0));
    const Slice IndexSlice = PushSlice(Indices.data(), sizeof(Indices));
    const Slice InverseBindMatrixSlice = PushSlice(InverseBind.data(), InverseBind.size() * sizeof(core::Mat4));
    const Slice SpIndexSlice = PushSlice(SparseIndices.data(), sizeof(SparseIndices));
    const Slice SpValueSlice = PushSlice(SparseDeltaPosition.data(), sizeof(SparseDeltaPosition));
    const Slice MorphTimeSlice = PushSlice(MorphKeyTimes.data(), sizeof(MorphKeyTimes));
    const Slice MorphWeightSlice = PushSlice(MorphKeyWeights.data(), sizeof(MorphKeyWeights));

    nlohmann::json NodesJson = nlohmann::json::array();
    std::vector<std::vector<int>> Children(JointCount);
    for (usize Index = 0; Index < JointCount; ++Index) {
        if (AllBones[Index].ParentIndex >= 0) {
            Children[static_cast<usize>(AllBones[Index].ParentIndex)].push_back(static_cast<int>(Index));
        }
    }
    for (usize Index = 0; Index < JointCount; ++Index) {
        nlohmann::json Node = {
            {"name", AllBones[Index].NodeName},
            {"translation", AllBones[Index].LocalTranslation},
        };
        if (!Children[Index].empty()) {
            Node["children"] = Children[Index];
        }
        NodesJson.push_back(std::move(Node));
    }
    const int MeshNodeIndex = static_cast<int>(JointCount);
    NodesJson.push_back({
        {"name", "BodyMesh"},
        {"mesh", 0},
        {"skin", 0},
    });

    std::vector<int> JointIndices(JointCount);
    nlohmann::json HumanBonesJson = nlohmann::json::array();
    for (usize Index = 0; Index < JointCount; ++Index) {
        JointIndices[Index] = static_cast<int>(Index);
        HumanBonesJson.push_back({
            {"bone", AllBones[Index].Vrm0BoneName},
            {"node", static_cast<int>(Index)},
            {"useDefaultValues", true},
        });
    }

    const std::array<Slice, 10> Views = {
        PositionSlice,
        NormalSlice,
        JointSlice,
        WeightSlice,
        IndexSlice,
        InverseBindMatrixSlice,
        SpIndexSlice,
        SpValueSlice,
        MorphTimeSlice,
        MorphWeightSlice,
    };
    nlohmann::json BufferViewsJson = nlohmann::json::array();
    for (const Slice& S : Views) {
        BufferViewsJson.push_back({
            {"buffer", 0},
            {"byteOffset", S.Offset},
            {"byteLength", S.Length},
        });
    }

    nlohmann::json AccessorsJson = nlohmann::json::array({
        {{"bufferView", 0},
         {"componentType", 5126},
         {"count", 4},
         {"type", "VEC3"},
         {"min", {-0.10f, 1.50f, -0.12f}},
         {"max", {0.10f, 1.70f, -0.12f}}},
        {{"bufferView", 1}, {"componentType", 5126}, {"count", 4}, {"type", "VEC3"}},
        {{"bufferView", 2}, {"componentType", 5123}, {"count", 4}, {"type", "VEC4"}},
        {{"bufferView", 3}, {"componentType", 5126}, {"count", 4}, {"type", "VEC4"}},
        {{"bufferView", 4}, {"componentType", 5123}, {"count", 6}, {"type", "SCALAR"}},
        {{"bufferView", 5}, {"componentType", 5126}, {"count", JointCount}, {"type", "MAT4"}},
        // Accessor 6: Sparse morph POSITION delta (no base bufferView, sparse count = 2)
        {{"componentType", 5126},
         {"count", 4},
         {"type", "VEC3"},
         {"min", {-0.02f, 0.0f, -0.01f}},
         {"max", {0.02f, 0.03f, 0.0f}},
         {"sparse",
          {{"count", 2}, {"indices", {{"bufferView", 6}, {"componentType", 5123}}}, {"values", {{"bufferView", 7}}}}}},
        // Accessors 7-8: morph weight animation key times and weights (1 target x 3 keys).
        {{"bufferView", 8},
         {"componentType", 5126},
         {"count", 3},
         {"type", "SCALAR"},
         {"min", {0.0f}},
         {"max", {1.0f}}},
        {{"bufferView", 9}, {"componentType", 5126}, {"count", 3}, {"type", "SCALAR"}},
    });

    nlohmann::json GltfJson = {
        {"asset", {{"version", "2.0"}, {"generator", "PlanaM5SyntheticVrm0"}}},
        {"extensionsUsed", {"VRM"}},
        {"scene", 0},
        {"scenes", nlohmann::json::array({{{"nodes", {0, MeshNodeIndex}}}})},
        {"nodes", std::move(NodesJson)},
        {"skins", nlohmann::json::array({{{"inverseBindMatrices", 5}, {"skeleton", 0}, {"joints", JointIndices}}})},
        {"materials",
         nlohmann::json::array(
             {{{"name", "FaceMToonMaterial"},
               {"pbrMetallicRoughness",
                {{"baseColorFactor", {0.95f, 0.85f, 0.80f, 1.0f}},
                 {"metallicFactor", 0.0f},
                 {"roughnessFactor", 0.9f}}}}}
         )},
        {"meshes",
         nlohmann::json::array(
             {{{"name", "HeadMesh"},
               {"primitives",
                nlohmann::json::array(
                    {{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}, {"JOINTS_0", 2}, {"WEIGHTS_0", 3}}},
                      {"indices", 4},
                      {"material", 0},
                      {"targets", nlohmann::json::array({{{"POSITION", 6}}})}}}
                )},
               {"extras", {{"targetNames", nlohmann::json::array({"FaceSmile"})}}}}}
         )},
        {"animations",
         nlohmann::json::array(
             {{{"name", "FaceSmilePulse"},
               {"samplers", nlohmann::json::array({{{"input", 7}, {"output", 8}, {"interpolation", "LINEAR"}}})},
               {"channels",
                nlohmann::json::array({{{"sampler", 0}, {"target", {{"node", MeshNodeIndex}, {"path", "weights"}}}}})}}}
         )},
        {"buffers", nlohmann::json::array({{{"byteLength", BinaryChunk.size()}}})},
        {"bufferViews", std::move(BufferViewsJson)},
        {"accessors", std::move(AccessorsJson)},
        {"extensions",
         {{"VRM",
           {{"exporterVersion", "UniVRM-0.99"},
            {"specVersion", "0.0"},
            {"humanoid", {{"humanBones", std::move(HumanBonesJson)}}},
            {"materialProperties", nlohmann::json::array({{{"name", "FaceMToonMaterial"}, {"shader", "VRM/MToon"}}})},
            {"blendShapeMaster",
             {{"blendShapeGroups",
               nlohmann::json::array(
                   {{{"name", "Joy"},
                     {"presetName", "joy"},
                     {"isBinary", false},
                     {"binds", nlohmann::json::array({{{"mesh", 0}, {"index", 0}, {"weight", 100.0f}}})}}}
               )}}}}}}},
    };

    const std::string JsonString = GltfJson.dump();
    std::vector<u8> JsonChunk;
    AppendAligned(JsonChunk, JsonString.data(), JsonString.size(), 0x20u);

    const u32 MagicGlb = 0x46546C67u;  // "glTF"
    const u32 VersionGlb = 2u;
    const u32 TotalBytes = static_cast<u32>(12u + 8u + JsonChunk.size() + 8u + BinaryChunk.size());
    const u32 JsonLength = static_cast<u32>(JsonChunk.size());
    const u32 JsonType = 0x4E4F534Au;  // "JSON"
    const u32 BinaryLength = static_cast<u32>(BinaryChunk.size());
    const u32 BinaryType = 0x004E4942u;  // "BIN\0"

    std::vector<u8> Glb;
    Glb.reserve(TotalBytes);
    const auto PushU32 = [&](u32 Value) {
        const usize Off = Glb.size();
        Glb.resize(Off + sizeof(u32));
        std::memcpy(Glb.data() + Off, &Value, sizeof(u32));
    };
    PushU32(MagicGlb);
    PushU32(VersionGlb);
    PushU32(TotalBytes);
    PushU32(JsonLength);
    PushU32(JsonType);
    Glb.insert(Glb.end(), JsonChunk.begin(), JsonChunk.end());
    PushU32(BinaryLength);
    PushU32(BinaryType);
    Glb.insert(Glb.end(), BinaryChunk.begin(), BinaryChunk.end());
    return Glb;
}
#endif

}  // namespace

TEST_CASE(
    "M5 Humanoid 55-bone Avatar, VRM 1.0 MToon/Morphs/AlphaBlend, and MPFB2 A-Pose Cooker",
    "[asset][cooker][vrm][m5]"
) {
    using namespace plana;

    STATIC_REQUIRE(sizeof(asset::MorphTargetBinaryDescription) == 16);
    STATIC_REQUIRE(sizeof(asset::MorphDeltaVertexBinary) == 32);
    STATIC_REQUIRE(asset::HumanoidBoneCount == 55u);
    STATIC_REQUIRE(asset::ExpressionPresetCount == 18u);

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    // 1. Verify cooked official VRoid Studio female humanoid (vroid_sample_a)
    const asset::CookedModelEntry* VroidPrefab = Assets.FindModelPrefab("engine://models/vroid_sample_a");
    REQUIRE(VroidPrefab != nullptr);
    CHECK(VroidPrefab->SkeletonLogicalPath == "engine://models/vroid_sample_a/skeleton");
    CHECK(VroidPrefab->AvatarLogicalPath == "engine://models/vroid_sample_a/avatar");
    CHECK_FALSE(VroidPrefab->Nodes.empty());

    const asset::HumanoidAvatarPtr VroidAvatar = Assets.FindOrLoadAvatar("engine://models/vroid_sample_a/avatar");
    REQUIRE(VroidAvatar != nullptr);
    CHECK(VroidAvatar->MappedBoneCount() == 54u);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftThumbMetacarpal) >= 0);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftThumbProximal) >= 0);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightThumbMetacarpal) >= 0);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightThumbProximal) >= 0);
    CHECK(VroidAvatar->HasRequiredHumanoidBones());
    CHECK(VroidAvatar->NormalizedFromNegativeZ);
    CHECK(VroidAvatar->ReferenceHipsHeightM > 0.65f);
    CHECK(VroidAvatar->TotalHeightM > 1.40f);

    // Verify all 5 standard humanoid sockets resolved valid joint indices and BackSocket sits
    // behind the spine (-Z in normalized character model space) despite non-identity joint frames.
    const asset::SkeletonLease VroidSkeletonLease =
        Assets.AdoptLease(Assets.LoadSkeletonSync("engine://models/vroid_sample_a/skeleton"));
    const asset::SkeletonAssetPtr VroidSkeleton = Assets.GetSkeleton(VroidSkeletonLease);
    REQUIRE(VroidSkeleton != nullptr);
    std::vector<core::Mat4> VroidBindModelMatrices;
    asset::ComputeSkeletonBindModelMatrices(*VroidSkeleton, VroidBindModelMatrices);

    for (const char* SocketName : {"RightHandSocket", "LeftHandSocket", "BackSocket", "HeadSocket", "PelvisSocket"}) {
        const asset::BoneSocketDescription* Socket = VroidAvatar->FindSocket(SocketName);
        REQUIRE(Socket != nullptr);
        REQUIRE(Socket->JointIndex >= 0);
        REQUIRE(std::cmp_less(Socket->JointIndex, VroidBindModelMatrices.size()));
    }
    if (const asset::BoneSocketDescription* BackSocket = VroidAvatar->FindSocket("BackSocket")) {
        const core::Mat4& ParentMatrix = VroidBindModelMatrices[static_cast<usize>(BackSocket->JointIndex)];
        const core::Vec4 BackModelPosition = ParentMatrix * core::Vec4{BackSocket->LocalOffset, 1.0f};
        CHECK(BackModelPosition.z < -0.10f);
    }

    // Verify VRM expressions mapped onto morph targets.
    const asset::ExpressionBindingDescription* HappyBind =
        VroidAvatar->FindExpressionPreset(asset::ExpressionPresetId::Happy);
    REQUIRE(HappyBind != nullptr);
    REQUIRE_FALSE(HappyBind->MorphBinds.empty());
    CHECK(HappyBind->MorphBinds[0].MorphTargetIndex >= 0);

    // Verify VRM meshes carry skinning + morph deltas + MToon & AlphaBlend materials.
    bool SawSkinnedMorphedMesh = false;
    bool SawToonMaterial = false;
    bool SawAlphaBlendMaterial = false;
    f32 MaxVroidMorphDeltaSquared = 0.0f;
    for (const asset::CookedModelNodeDescription& Node : VroidPrefab->Nodes) {
        if (Node.MeshLogicalPath.empty()) {
            continue;
        }
        const asset::MeshLease MeshLease = Assets.AdoptLease(Assets.LoadMeshSync(Node.MeshLogicalPath));
        const asset::MeshAssetPtr Mesh = Assets.GetMesh(MeshLease);
        REQUIRE(Mesh != nullptr);
        CHECK(Mesh->HasSkinning());
        if (Mesh->HasMorphTargets()) {
            SawSkinnedMorphedMesh = true;
            for (const asset::MorphDeltaVertexBinary& Delta : Mesh->MorphDeltas) {
                const f32 D2 = Delta.DeltaPosition[0] * Delta.DeltaPosition[0] +
                    Delta.DeltaPosition[1] * Delta.DeltaPosition[1] + Delta.DeltaPosition[2] * Delta.DeltaPosition[2];
                MaxVroidMorphDeltaSquared = std::max(MaxVroidMorphDeltaSquared, D2);
            }
        }
        for (const std::string& MaterialKey : Mesh->MaterialSlotPaths) {
            const asset::MaterialLease MaterialLease = Assets.AdoptLease(Assets.LoadMaterialSync(MaterialKey));
            const asset::MaterialAssetPtr Material = Assets.GetMaterial(MaterialLease);
            REQUIRE(Material != nullptr);
            if (Material->Description.ShadingModel == asset::ShadingModelId::Toon) {
                SawToonMaterial = true;
            }
            if (Material->Description.AlphaMode == asset::MaterialAlphaMode::Blend) {
                SawAlphaBlendMaterial = true;
            }
        }
    }
    CHECK(SawSkinnedMorphedMesh);
    CHECK(MaxVroidMorphDeltaSquared > 1e-6f);
    CHECK(SawToonMaterial);
    CHECK(SawAlphaBlendMaterial);

    // 2. Verify the MPFB2 53-bone A-pose animation skeleton (mpfb2_human, no meshes): auto-mapping, T-pose delta,
    // and the humanoid clips.
    const asset::CookedModelEntry* CookedMpfbPrefab = Assets.FindModelPrefab("engine://models/mpfb2_human");
    REQUIRE(CookedMpfbPrefab != nullptr);
    CHECK(CookedMpfbPrefab->SkeletonLogicalPath == "engine://models/mpfb2_human/skeleton");
    CHECK(CookedMpfbPrefab->AvatarLogicalPath == "engine://models/mpfb2_human/avatar");
    CHECK(CookedMpfbPrefab->Nodes.empty());

    const asset::HumanoidAvatarPtr CookedMpfbAvatar = Assets.FindOrLoadAvatar("engine://models/mpfb2_human/avatar");
    REQUIRE(CookedMpfbAvatar != nullptr);
    CHECK(CookedMpfbAvatar->MappedBoneCount() == 52u);
    CHECK(CookedMpfbAvatar->HasRequiredHumanoidBones());
    CHECK(CookedMpfbAvatar->TotalHeightM > VroidAvatar->TotalHeightM + 0.12f);

    const auto& LeftArmMap = CookedMpfbAvatar->Bones[static_cast<usize>(asset::HumanoidBoneId::LeftUpperArm)];
    REQUIRE(LeftArmMap.IsMapped());
    const f32 ArmBindDotTPose = std::abs(glm::dot(LeftArmMap.BindModelRotation, LeftArmMap.TPoseModelRotation));
    CHECK(ArmBindDotTPose < 0.995f);

    const auto& LeftIndexMap = CookedMpfbAvatar->Bones[static_cast<usize>(asset::HumanoidBoneId::LeftIndexProximal)];
    REQUIRE(LeftIndexMap.IsMapped());
    const f32 FingerBindDotTPose = std::abs(glm::dot(LeftIndexMap.BindModelRotation, LeftIndexMap.TPoseModelRotation));
    CHECK(FingerBindDotTPose < 0.995f);

    // Verify malformed / null-typed .avatar.json fields never throw nlohmann::json::type_error.
    {
        asset::HumanoidAvatarData MalformedAvatar{};
        const char* NullTypedJson = R"({
            "schema_version": "bad_type",
            "skeleton_path": null,
            "hips_height_m": "nan_str",
            "bones": {
                "Hips": { "joint": null, "joint_index": "bad" }
            },
            "sockets": [
                { "name": null, "parent_bone": 123, "offset": ["bad"] }
            ],
            "expressions": {
                "Happy": { "is_binary": "nope", "morphs": [{ "mesh": null, "index": "x" }] }
            }
        })";
        REQUIRE_NOTHROW(asset::ParseHumanoidAvatarFromJson(NullTypedJson, MalformedAvatar));
    }

    // Verify cooked animation clip preserves ANJN target names and humanoid bone IDs.
    const asset::AnimationLease IdleLease =
        Assets.AdoptLease(Assets.LoadAnimationSync("engine://models/mpfb2_human/anim_Idle"));
    const asset::AnimationAssetPtr IdleClip = Assets.GetAnimation(IdleLease);
    REQUIRE(IdleClip != nullptr);
    CHECK_FALSE(IdleClip->ChannelTargetNames.empty());
    CHECK(IdleClip->SourceHipsHeightM > 0.80f);

    bool SawHumanoidChannel = false;
    for (const asset::AnimationChannelBinaryDescription& Ch : IdleClip->Channels) {
        if ((Ch.ChannelFlags & asset::AnimationChannelFlags::HasHumanoidBone) != 0u &&
            Ch.HumanoidBone < static_cast<u8>(asset::HumanoidBoneCount)) {
            SawHumanoidChannel = true;
        }
    }
    CHECK(SawHumanoidChannel);

#if defined(PLANA_HAS_COOKER)
    // 4. Cook synthetic VRM 0.x (-Z facing, VRM/MToon, sparse morph, blendShapeMaster "joy")!
    ScopedTemporaryDirectory Temporary("plana_m5_vrm0_test");
    const std::filesystem::path Vrm0Path = Temporary.Path / "synthetic_vrm0.vrm";
    const std::filesystem::path CookedOutputDirectory = Temporary.Path / "cooked";
    {
        const std::vector<u8> GlbBytes = BuildSyntheticVrm0Glb();
        std::ofstream Out(Vrm0Path, std::ios::binary);
        REQUIRE(Out.is_open());
        Out.write(reinterpret_cast<const char*>(GlbBytes.data()), static_cast<std::streamsize>(GlbBytes.size()));
    }

    cooker::GltfCookOptions Options{};
    Options.LogicalPrefix = "engine://models/vrm0_unit";
    Options.ForceRecook = true;
    const cooker::GltfCookSummary Summary =
        cooker::CookGltfFile(Vrm0Path.string(), CookedOutputDirectory.string(), Options);
    INFO("VRM 0.x cook error (if any): " << Summary.ErrorMessage);
    REQUIRE(Summary.Success);

    platform::VirtualFileSystem TemporaryVfs;
    REQUIRE(TemporaryVfs.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.string()}));
    asset::AssetManager TemporaryAssets;
    REQUIRE(TemporaryAssets.Initialize(TemporaryVfs, Jobs));

    const asset::HumanoidAvatarPtr Vrm0Avatar = TemporaryAssets.FindOrLoadAvatar("engine://models/vrm0_unit/avatar");
    REQUIRE(Vrm0Avatar != nullptr);
    CHECK(Vrm0Avatar->HasRequiredHumanoidBones());
    CHECK(Vrm0Avatar->NormalizedFromNegativeZ);

    // Verify 180-degree Y normalization flipped LeftUpperArm from -X (VRM 0.x -Z space) to +X!
    const asset::SkeletonLease Vrm0SkeletonLease =
        TemporaryAssets.AdoptLease(TemporaryAssets.LoadSkeletonSync("engine://models/vrm0_unit/skeleton"));
    const asset::SkeletonAssetPtr Vrm0Skeleton = TemporaryAssets.GetSkeleton(Vrm0SkeletonLease);
    REQUIRE(Vrm0Skeleton != nullptr);
    std::vector<core::Mat4> BindModelMatrices;
    asset::ComputeSkeletonBindModelMatrices(*Vrm0Skeleton, BindModelMatrices);
    const i32 LeftArmJoint = Vrm0Avatar->FindJointIndex(asset::HumanoidBoneId::LeftUpperArm);
    REQUIRE(LeftArmJoint >= 0);
    CHECK(BindModelMatrices[static_cast<usize>(LeftArmJoint)][3].x > 0.10f);

    // Verify VRM 0.x "joy" mapped to ExpressionPresetId::Happy and sparse morph target survived!
    const asset::ExpressionBindingDescription* Vrm0Happy =
        Vrm0Avatar->FindExpressionPreset(asset::ExpressionPresetId::Happy);
    REQUIRE(Vrm0Happy != nullptr);
    REQUIRE_FALSE(Vrm0Happy->MorphBinds.empty());
    CHECK(Vrm0Happy->MorphBinds[0].MorphTargetIndex == 0);

    const asset::MaterialLease Vrm0MaterialLease =
        TemporaryAssets.AdoptLease(TemporaryAssets.LoadMaterialSync("engine://models/vrm0_unit/mat_0"));
    const asset::MaterialAssetPtr Vrm0Material = TemporaryAssets.GetMaterial(Vrm0MaterialLease);
    REQUIRE(Vrm0Material != nullptr);
    CHECK(Vrm0Material->Description.ShadingModel == asset::ShadingModelId::Toon);

    // Verify a glTF morph `weights` animation channel cooks into a MorphWeights channel on the mesh, one value per
    // morph target, keeping its keys.
    const asset::AnimationLease MorphClipLease =
        TemporaryAssets.AdoptLease(TemporaryAssets.LoadAnimationSync("engine://models/vrm0_unit/anim_FaceSmilePulse"));
    const asset::AnimationAssetPtr MorphClip = TemporaryAssets.GetAnimation(MorphClipLease);
    REQUIRE(MorphClip != nullptr);
    bool SawMorphChannel = false;
    for (const asset::AnimationChannelBinaryDescription& Ch : MorphClip->Channels) {
        if (Ch.TargetProperty == asset::AnimationTargetProperty::MorphWeights) {
            SawMorphChannel = true;
            CHECK(Ch.ValueArity == 1u);
            CHECK(Ch.SampleCount == 3u);
            REQUIRE(MorphClip->KeyframeValues.size() >= Ch.FirstValueIndex + 3u);
            CHECK(MorphClip->KeyframeValues[Ch.FirstValueIndex + 1u] == Catch::Approx(1.0f));
        }
    }
    CHECK(SawMorphChannel);

    // 5. Verify MPFB2 Game-Engine / Quaternius UAL 53-bone naming (root@Y=0 + pelvis@Y=0.95 +
    // thumb_01_l..pinky_03_r + ARKit split eyeBlinkLeft/Right synthesis)!
    asset::SkeletonAssetData MpfbSkeleton{};
    MpfbSkeleton.LogicalPath = "mpfb_test/skeleton";
    const auto PushMpfbJoint = [&](const char* Name, i32 Parent, core::Vec3 LocalT) -> i32 {
        const auto Index = static_cast<i32>(MpfbSkeleton.Joints.size());
        MpfbSkeleton.Joints.push_back(
            asset::SkeletonJointDescription{
                .Name = Name,
                .ParentIndex = Parent,
                .BindTranslation = LocalT,
            }
        );
        return Index;
    };
    const i32 JRoot = PushMpfbJoint("root", -1, {0.0f, 0.0f, 0.0f});
    const i32 JPelvis = PushMpfbJoint("pelvis", JRoot, {0.0f, 0.95f, 0.0f});
    const i32 JSpine1 = PushMpfbJoint("spine_01", JPelvis, {0.0f, 0.12f, 0.0f});
    const i32 JSpine2 = PushMpfbJoint("spine_02", JSpine1, {0.0f, 0.14f, 0.0f});
    const i32 JSpine3 = PushMpfbJoint("spine_03", JSpine2, {0.0f, 0.14f, 0.0f});
    const i32 JNeck = PushMpfbJoint("neck_01", JSpine3, {0.0f, 0.14f, 0.0f});
    (void)PushMpfbJoint("head", JNeck, {0.0f, 0.10f, 0.0f});

    const i32 JClavicleL = PushMpfbJoint("clavicle_l", JSpine3, {0.06f, 0.10f, 0.0f});
    const i32 JUpArmL = PushMpfbJoint("upperarm_l", JClavicleL, {0.12f, 0.0f, 0.0f});
    const i32 JLowerArmL = PushMpfbJoint("lowerarm_l", JUpArmL, {0.26f, 0.0f, 0.0f});
    const i32 JHandL = PushMpfbJoint("hand_l", JLowerArmL, {0.24f, 0.0f, 0.0f});
    const i32 JClavicleR = PushMpfbJoint("clavicle_r", JSpine3, {-0.06f, 0.10f, 0.0f});
    const i32 JUpArmR = PushMpfbJoint("upperarm_r", JClavicleR, {-0.12f, 0.0f, 0.0f});
    const i32 JLowerArmR = PushMpfbJoint("lowerarm_r", JUpArmR, {-0.26f, 0.0f, 0.0f});
    const i32 JHandR = PushMpfbJoint("hand_r", JLowerArmR, {-0.24f, 0.0f, 0.0f});

    const i32 JThighL = PushMpfbJoint("thigh_l", JPelvis, {0.10f, -0.05f, 0.0f});
    const i32 JCalfL = PushMpfbJoint("calf_l", JThighL, {0.0f, -0.44f, 0.0f});
    const i32 JFootL = PushMpfbJoint("foot_l", JCalfL, {0.0f, -0.42f, 0.0f});
    (void)PushMpfbJoint("ball_l", JFootL, {0.0f, -0.04f, 0.10f});
    const i32 JThighR = PushMpfbJoint("thigh_r", JPelvis, {-0.10f, -0.05f, 0.0f});
    const i32 JCalfR = PushMpfbJoint("calf_r", JThighR, {0.0f, -0.44f, 0.0f});
    const i32 JFootR = PushMpfbJoint("foot_r", JCalfR, {0.0f, -0.42f, 0.0f});
    (void)PushMpfbJoint("ball_r", JFootR, {0.0f, -0.04f, 0.10f});

    for (const char* Finger : {"thumb", "index", "middle", "ring", "pinky"}) {
        for (const char* Side : {"l", "r"}) {
            const i32 HandParent = (Side[0] == 'l') ? JHandL : JHandR;
            const std::string B1 = std::string(Finger) + "_01_" + Side;
            const std::string B2 = std::string(Finger) + "_02_" + Side;
            const std::string B3 = std::string(Finger) + "_03_" + Side;
            const i32 P1 = PushMpfbJoint(B1.c_str(), HandParent, {0.02f, 0.0f, 0.0f});
            const i32 P2 = PushMpfbJoint(B2.c_str(), P1, {0.02f, 0.0f, 0.0f});
            (void)PushMpfbJoint(B3.c_str(), P2, {0.02f, 0.0f, 0.0f});
        }
    }

    std::unordered_map<usize, u32> IdentityNodeMap;
    for (usize JIndex = 0; JIndex < MpfbSkeleton.Joints.size(); ++JIndex) {
        IdentityNodeMap[JIndex] = static_cast<u32>(JIndex);
    }
    const std::array<std::string, 1> MpfbMeshes = {"mpfb_test/mesh_0"};
    const std::array<i32, 1> MpfbNodeMesh = {0};
    const std::array<std::vector<std::string>, 1> MpfbMorphs = {
        std::vector<std::string>{"eyeBlinkLeft", "eyeBlinkRight", "mouthSmileLeft", "jawOpen"},
    };
    const asset::HumanoidAvatarData MpfbAvatar = cooker::BuildCookedHumanoidAvatar(
        MpfbSkeleton,
        cooker::VrmExtractedMetadata{},
        IdentityNodeMap,
        MpfbMeshes,
        MpfbNodeMesh,
        MpfbMorphs,
        false,
        {}
    );

    CHECK(MpfbAvatar.HasRequiredHumanoidBones());
    CHECK(MpfbAvatar.MappedBoneCount() == 52u);
    CHECK(MpfbAvatar.FindJointIndex(asset::HumanoidBoneId::Hips) == JPelvis);
    CHECK(MpfbAvatar.ReferenceHipsHeightM == Catch::Approx(0.95f));
    const asset::ExpressionBindingDescription* MpfbBlink =
        MpfbAvatar.FindExpressionPreset(asset::ExpressionPresetId::Blink);
    REQUIRE(MpfbBlink != nullptr);
    CHECK(MpfbBlink->MorphBinds.size() == 2u);

    TemporaryAssets.Shutdown();
#endif

    Assets.Shutdown();
    Jobs.Shutdown();
}

// The standard humanoid (docs/ARCHITECTURE.md "표준 휴머노이드"): the one mannequin samples and tests show, the
// animation skeleton every clip is made for, and the default character capsule sized for the mannequin. A change to
// the mannequin, the clips, or the capsule must keep this.
TEST_CASE("Standard mannequin matches the standard humanoid spec", "[asset][humanoid][standard-humanoid]") {
    using namespace plana;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const auto CheckHumanoidBones = [](const asset::HumanoidAvatarData& Avatar, const char* Label) {
        CHECK(Avatar.HasRequiredHumanoidBones());
        // Every VRM 1.0 bone but the eyes and jaw maps to the engine's humanoid.
        for (usize BoneIndex = 0; BoneIndex < asset::HumanoidBoneCount; ++BoneIndex) {
            const auto Bone = static_cast<asset::HumanoidBoneId>(BoneIndex);
            const bool ExpectedMissing = Bone == asset::HumanoidBoneId::LeftEye ||
                Bone == asset::HumanoidBoneId::RightEye || Bone == asset::HumanoidBoneId::Jaw;
            INFO(Label << " bone " << asset::HumanoidBoneIdToVrmName(Bone));
            CHECK(Avatar.Bones[BoneIndex].IsMapped() != ExpectedMissing);
        }
        // Feet stand flat in the bind pose and stay so in the T-pose reference, however far the legs above swing.
        for (const asset::HumanoidBoneId Foot :
             {asset::HumanoidBoneId::LeftFoot,
              asset::HumanoidBoneId::RightFoot,
              asset::HumanoidBoneId::LeftToes,
              asset::HumanoidBoneId::RightToes}) {
            const asset::HumanoidBoneMapping& Map = Avatar.Bones[static_cast<usize>(Foot)];
            INFO(Label << " bone " << asset::HumanoidBoneIdToVrmName(Foot));
            CHECK(std::abs(glm::dot(Map.BindModelRotation, Map.TPoseModelRotation)) > 0.99999f);
        }
    };

    // Standard mannequin (ual_mannequin, Quaternius UAL1, UE bone names): stands on Y = 0, 1.75 m tall (built by
    // scripts/build_ual_mannequin.py).
    const asset::HumanoidAvatarPtr Avatar = Assets.FindOrLoadAvatar("engine://models/ual_mannequin/avatar");
    REQUIRE(Avatar != nullptr);
    CheckHumanoidBones(*Avatar, "mannequin");
    const asset::MeshLease MeshLease = Assets.AdoptLease(Assets.LoadMeshSync("engine://models/ual_mannequin/mesh_0"));
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(MeshLease);
    REQUIRE(Mesh != nullptr);
    CHECK((Mesh->Header.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u);
    CHECK(Mesh->MaterialSlotPaths.size() == 2u);
    const f32 HeightM = Mesh->Header.BoundsMax[1] - Mesh->Header.BoundsMin[1];
    CHECK(std::abs(Mesh->Header.BoundsMin[1]) < 0.02f);
    CHECK(std::abs(HeightM - 1.75f) < 0.02f);

    // Animation skeleton (mpfb2_human, MPFB2 rig): holds the clips and no meshes, so it is never a second mannequin.
    const asset::HumanoidAvatarPtr ClipAvatar = Assets.FindOrLoadAvatar("engine://models/mpfb2_human/avatar");
    REQUIRE(ClipAvatar != nullptr);
    CheckHumanoidBones(*ClipAvatar, "animation skeleton");
    const asset::CookedModelEntry* ClipModel = Assets.FindModelPrefab("engine://models/mpfb2_human");
    REQUIRE(ClipModel != nullptr);
    CHECK(ClipModel->Nodes.empty());

    // Base clip set.
    for (const char* Clip :
         {"engine://models/mpfb2_human/anim_Idle",
          "engine://models/mpfb2_human/anim_WalkFwd",
          "engine://models/mpfb2_human/anim_RunFwd",
          "engine://models/mpfb2_human/anim_Jump"}) {
        INFO("clip " << Clip);
        const asset::AnimationAssetHandle ClipHandle = Assets.LoadAnimationSync(Clip);
        CHECK(ClipHandle.IsValid());
        Assets.ReleaseAnimation(ClipHandle);
    }

    // Collision capsule (default character tuning profile): covers the mannequin with at most 0.15 m above its head.
    std::string TuningText;
    REQUIRE(Vfs.ReadText("engine://config/character_tuning.json", TuningText));
    const nlohmann::json Tuning = nlohmann::json::parse(TuningText);
    const nlohmann::json& Profile = Tuning.at("profiles").at(Tuning.at("default_profile").get<std::string>());
    const f32 CapsuleHeightM =
        2.0f * (Profile.at("capsule_radius_m").get<f32>() + Profile.at("standing_capsule_half_height_m").get<f32>());
    CHECK(CapsuleHeightM >= HeightM);
    CHECK(CapsuleHeightM <= HeightM + 0.15f);

    Assets.Shutdown();
    Jobs.Shutdown();
}
