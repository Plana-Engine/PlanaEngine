#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/platform/FileSystem.h"

#if defined(PLANA_HAS_COOKER)
#include "TestJsonText.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#endif

namespace {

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

struct SyntheticVrm0Bone {
    const char* Vrm0BoneName;
    const char* NodeName;
    plana::i32 ParentIndex;
    std::array<plana::f32, 3> LocalTranslation;
};

// VRM 0.x faces -Z, so the left arm extends along -X and the right arm along +X.
constexpr std::array<SyntheticVrm0Bone, 17> SyntheticVrm0Bones = {{
    {.Vrm0BoneName = "hips", .NodeName = "J_Bip_C_Hips", .ParentIndex = -1, .LocalTranslation = {0.0f, 0.92f, 0.0f}},
    {.Vrm0BoneName = "spine", .NodeName = "J_Bip_C_Spine", .ParentIndex = 0, .LocalTranslation = {0.0f, 0.12f, 0.0f}},
    {.Vrm0BoneName = "chest", .NodeName = "J_Bip_C_Chest", .ParentIndex = 1, .LocalTranslation = {0.0f, 0.16f, 0.0f}},
    {.Vrm0BoneName = "neck", .NodeName = "J_Bip_C_Neck", .ParentIndex = 2, .LocalTranslation = {0.0f, 0.22f, 0.0f}},
    {.Vrm0BoneName = "head", .NodeName = "J_Bip_C_Head", .ParentIndex = 3, .LocalTranslation = {0.0f, 0.10f, -0.02f}},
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

constexpr plana::usize SyntheticVrm0JointCount = SyntheticVrm0Bones.size();  // 17 joints (nodes 0..16), mesh node = 17

struct GlbBufferSlice {
    plana::usize Offset = 0;
    plana::usize Length = 0;
};

[[nodiscard]] std::vector<plana::core::Mat4> SyntheticVrm0InverseBindMatrices() {
    using namespace plana;
    const usize JointCount = SyntheticVrm0JointCount;
    std::vector<core::Vec3> WorldPosition(JointCount, core::Vec3{0.0f});
    std::vector<core::Mat4> InverseBind(JointCount, core::Mat4{1.0f});
    for (usize Index = 0; Index < JointCount; ++Index) {
        const core::Vec3 Local{
            SyntheticVrm0Bones[Index].LocalTranslation[0],
            SyntheticVrm0Bones[Index].LocalTranslation[1],
            SyntheticVrm0Bones[Index].LocalTranslation[2]
        };
        const plana::i32 Parent = SyntheticVrm0Bones[Index].ParentIndex;
        WorldPosition[Index] = (Parent >= 0) ? (WorldPosition[static_cast<usize>(Parent)] + Local) : Local;
        InverseBind[Index] = glm::translate(core::Mat4{1.0f}, -WorldPosition[Index]);
    }
    return InverseBind;
}

// A head quad skinned to the head joint, one sparse morph target, and that target's weight curve.
[[nodiscard]] std::array<GlbBufferSlice, 10> AppendSyntheticVrm0Buffers(std::vector<plana::u8>& BinaryChunk) {
    using namespace plana;
    const std::vector<core::Mat4> InverseBind = SyntheticVrm0InverseBindMatrices();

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

    const std::array<u16, 2> SparseIndices = {0u, 1u};
    const std::array<f32, 6> SparseDeltaPosition = {-0.02f, 0.03f, -0.01f, 0.02f, 0.03f, -0.01f};

    const std::array<f32, 3> MorphKeyTimes = {0.0f, 0.5f, 1.0f};
    const std::array<f32, 3> MorphKeyWeights = {0.0f, 1.0f, 0.0f};

    const auto PushSlice = [&](const void* Ptr, usize Bytes) -> GlbBufferSlice {
        const usize Off = BinaryChunk.size();
        AppendAligned(BinaryChunk, Ptr, Bytes, 0u);
        return GlbBufferSlice{.Offset = Off, .Length = Bytes};
    };
    return {
        PushSlice(Positions.data(), sizeof(Positions)),
        PushSlice(Normals.data(), sizeof(Normals)),
        PushSlice(Joints0.data(), sizeof(Joints0)),
        PushSlice(Weights0.data(), sizeof(Weights0)),
        PushSlice(Indices.data(), sizeof(Indices)),
        PushSlice(InverseBind.data(), InverseBind.size() * sizeof(core::Mat4)),
        PushSlice(SparseIndices.data(), sizeof(SparseIndices)),
        PushSlice(SparseDeltaPosition.data(), sizeof(SparseDeltaPosition)),
        PushSlice(MorphKeyTimes.data(), sizeof(MorphKeyTimes)),
        PushSlice(MorphKeyWeights.data(), sizeof(MorphKeyWeights)),
    };
}

[[nodiscard]] plana::core::Json SyntheticVrm0Nodes() {
    using namespace plana;
    const usize JointCount = SyntheticVrm0JointCount;
    core::Json NodesJson = core::Json::MakeArray();
    std::vector<std::vector<plana::i32>> Children(JointCount);
    for (usize Index = 0; Index < JointCount; ++Index) {
        if (SyntheticVrm0Bones[Index].ParentIndex >= 0) {
            Children[static_cast<usize>(SyntheticVrm0Bones[Index].ParentIndex)].push_back(
                static_cast<plana::i32>(Index)
            );
        }
    }
    for (usize Index = 0; Index < JointCount; ++Index) {
        core::Json Node = {
            {"name", SyntheticVrm0Bones[Index].NodeName},
            {"translation", SyntheticVrm0Bones[Index].LocalTranslation},
        };
        if (!Children[Index].empty()) {
            Node["children"] = Children[Index];
        }
        NodesJson.PushBack(std::move(Node));
    }
    NodesJson.PushBack({
        {"name", "BodyMesh"},
        {"mesh", 0},
        {"skin", 0},
    });
    return NodesJson;
}

[[nodiscard]] plana::core::Json SyntheticVrm0HumanBones() {
    using namespace plana;
    core::Json HumanBonesJson = core::Json::MakeArray();
    for (usize Index = 0; Index < SyntheticVrm0JointCount; ++Index) {
        HumanBonesJson.PushBack({
            {"bone", SyntheticVrm0Bones[Index].Vrm0BoneName},
            {"node", static_cast<plana::i32>(Index)},
            {"useDefaultValues", true},
        });
    }
    return HumanBonesJson;
}

[[nodiscard]] plana::core::Json SyntheticVrm0Accessors() {
    using namespace plana;
    const usize JointCount = SyntheticVrm0JointCount;
    core::Json AccessorsJson = core::Json::MakeArray({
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
        {{"componentType", 5126},
         {"count", 4},
         {"type", "VEC3"},
         {"min", {-0.02f, 0.0f, -0.01f}},
         {"max", {0.02f, 0.03f, 0.0f}},
         {"sparse",
          {{"count", 2}, {"indices", {{"bufferView", 6}, {"componentType", 5123}}}, {"values", {{"bufferView", 7}}}}}},
        {{"bufferView", 8},
         {"componentType", 5126},
         {"count", 3},
         {"type", "SCALAR"},
         {"min", {0.0f}},
         {"max", {1.0f}}},
        {{"bufferView", 9}, {"componentType", 5126}, {"count", 3}, {"type", "SCALAR"}},
    });
    return AccessorsJson;
}

[[nodiscard]] std::vector<plana::u8> PackGlb(
    const plana::core::Json& GltfJson,
    const std::vector<plana::u8>& BinaryChunk
) {
    using namespace plana;
    const std::string JsonString = core::ToCompactJsonText(GltfJson);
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

[[nodiscard]] std::vector<plana::u8> BuildSyntheticVrm0Glb() {
    using namespace plana;
    std::vector<u8> BinaryChunk;
    const std::array<GlbBufferSlice, 10> Views = AppendSyntheticVrm0Buffers(BinaryChunk);
    core::Json BufferViewsJson = core::Json::MakeArray();
    for (const GlbBufferSlice& S : Views) {
        BufferViewsJson.PushBack({
            {"buffer", 0},
            {"byteOffset", S.Offset},
            {"byteLength", S.Length},
        });
    }

    std::vector<plana::i32> JointIndices(SyntheticVrm0JointCount);
    for (usize Index = 0; Index < SyntheticVrm0JointCount; ++Index) {
        JointIndices[Index] = static_cast<plana::i32>(Index);
    }
    const auto MeshNodeIndex = static_cast<plana::i32>(SyntheticVrm0JointCount);

    core::Json GltfJson = {
        {"asset", {{"version", "2.0"}, {"generator", "PlanaSyntheticVrm0"}}},
        {"extensionsUsed", {"VRM"}},
        {"scene", 0},
        {"scenes", core::Json::MakeArray({{{"nodes", {0, MeshNodeIndex}}}})},
        {"nodes", SyntheticVrm0Nodes()},
        {"skins", core::Json::MakeArray({{{"inverseBindMatrices", 5}, {"skeleton", 0}, {"joints", JointIndices}}})},
        {"materials",
         core::Json::MakeArray(
             {{{"name", "FaceMToonMaterial"},
               {"pbrMetallicRoughness",
                {{"baseColorFactor", {0.95f, 0.85f, 0.80f, 1.0f}},
                 {"metallicFactor", 0.0f},
                 {"roughnessFactor", 0.9f}}}}}
         )},
        {"meshes",
         core::Json::MakeArray(
             {{{"name", "HeadMesh"},
               {"primitives",
                core::Json::MakeArray(
                    {{{"attributes", {{"POSITION", 0}, {"NORMAL", 1}, {"JOINTS_0", 2}, {"WEIGHTS_0", 3}}},
                      {"indices", 4},
                      {"material", 0},
                      {"targets", core::Json::MakeArray({{{"POSITION", 6}}})}}}
                )},
               {"extras", {{"targetNames", core::Json::MakeArray({"FaceSmile"})}}}}}
         )},
        {"animations",
         core::Json::MakeArray(
             {{{"name", "FaceSmilePulse"},
               {"samplers", core::Json::MakeArray({{{"input", 7}, {"output", 8}, {"interpolation", "LINEAR"}}})},
               {"channels",
                core::Json::MakeArray({{{"sampler", 0}, {"target", {{"node", MeshNodeIndex}, {"path", "weights"}}}}})}}}
         )},
        {"buffers", core::Json::MakeArray({{{"byteLength", BinaryChunk.size()}}})},
        {"bufferViews", std::move(BufferViewsJson)},
        {"accessors", SyntheticVrm0Accessors()},
        {"extensions",
         {{"VRM",
           {{"exporterVersion", "UniVRM-0.99"},
            {"specVersion", "0.0"},
            {"humanoid", {{"humanBones", SyntheticVrm0HumanBones()}}},
            {"materialProperties", core::Json::MakeArray({{{"name", "FaceMToonMaterial"}, {"shader", "VRM/MToon"}}})},
            {"blendShapeMaster",
             {{"blendShapeGroups",
               core::Json::MakeArray(
                   {{{"name", "Joy"},
                     {"presetName", "joy"},
                     {"isBinary", false},
                     {"binds", core::Json::MakeArray({{{"mesh", 0}, {"index", 0}, {"weight", 100.0f}}})}}}
               )}}}}}}},
    };

    return PackGlb(GltfJson, BinaryChunk);
}
#endif

}  // namespace

namespace {

struct LoadedContent {
    plana::core::JobSystem Jobs;
    plana::platform::VirtualFileSystem Vfs;
    plana::asset::AssetManager Assets;

    explicit LoadedContent(const std::filesystem::path& ContentRoot = plana::test::GetContentDirectory()) {
        Jobs.Initialize(2);
        Vfs.Initialize(plana::platform::VfsConfig{.CustomContentRoot = ContentRoot.string()});
        REQUIRE(Assets.Initialize(Vfs, Jobs));
    }
    LoadedContent(const LoadedContent&) = delete;
    LoadedContent& operator=(const LoadedContent&) = delete;
    ~LoadedContent() {
        Assets.Shutdown();
        Jobs.Shutdown();
    }
};

}  // namespace

TEST_CASE("The humanoid and morph formats keep their sizes", "[cooker][asset][vrm]") {
    using namespace plana;
    STATIC_REQUIRE(sizeof(asset::MorphTargetBinaryDescription) == 12);
    STATIC_REQUIRE(sizeof(asset::MorphDeltaVertexBinary) == 32);
    STATIC_REQUIRE(asset::HumanoidBoneCount == 55u);
    STATIC_REQUIRE(asset::ExpressionPresetCount == 18u);
}

TEST_CASE("A cooked VRM model has a full humanoid avatar with sockets and expressions", "[cooker][asset][vrm]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    LoadedContent Content;
    asset::AssetManager& Assets = Content.Assets;
    const asset::CookedModelEntry* VroidPrefab =
        Assets.FindModelPrefab("engine://models/vroid_sample_a/vroid_sample_a.vrm");
    REQUIRE(VroidPrefab != nullptr);
    CHECK(VroidPrefab->SkeletonLogicalPath == "engine://models/vroid_sample_a/vroid_sample_a.vrm/skeleton");
    CHECK(VroidPrefab->AvatarLogicalPath == "engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
    CHECK_FALSE(VroidPrefab->Nodes.empty());

    const asset::HumanoidAvatarPtr VroidAvatar =
        Assets.FindOrLoadAvatar("engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
    REQUIRE(VroidAvatar != nullptr);
    CHECK(VroidAvatar->MappedBoneCount() == 54u);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftThumbMetacarpal) >= 0);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::LeftThumbProximal) >= 0);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightThumbMetacarpal) >= 0);
    CHECK(VroidAvatar->FindJointIndex(asset::HumanoidBoneId::RightThumbProximal) >= 0);
    CHECK(VroidAvatar->HasRequiredHumanoidBones());
    // A VRM 0.x model already faces the engine's forward (-Z), so the cooker leaves it as it is.
    CHECK_FALSE(VroidAvatar->TurnedToEngineForward);
    CHECK(VroidAvatar->ReferenceHipsHeightM > 0.65f);
    CHECK(VroidAvatar->TotalHeightM > 1.40f);

    const asset::SkeletonLease VroidSkeletonLease =
        Assets.LoadSkeletonSync("engine://models/vroid_sample_a/vroid_sample_a.vrm/skeleton");
    const asset::SkeletonAssetPtr VroidSkeleton = Assets.GetSkeleton(VroidSkeletonLease.Get());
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
        CHECK(BackModelPosition.z > 0.10f);
    }

    const asset::ExpressionBindingDescription* HappyBind =
        VroidAvatar->FindExpressionPreset(asset::ExpressionPresetId::Happy);
    REQUIRE(HappyBind != nullptr);
    REQUIRE_FALSE(HappyBind->MorphBinds.empty());
    CHECK(HappyBind->MorphBinds[0].MorphTargetIndex >= 0);

    // Its trousers are a wide mesh that the alpha cutout leaves only at the top of the thigh.
    const auto Thigh = std::ranges::find(
        VroidAvatar->BodyShapes,
        asset::HumanoidBoneId::LeftUpperLeg,
        &asset::BodyShapeDescription::Bone
    );
    REQUIRE(Thigh != VroidAvatar->BodyShapes.end());
    CHECK(Thigh->EndRadiusM < 0.05f);
}

TEST_CASE("A cooked VRM model has skinned meshes with morphs, and toon and blended materials", "[cooker][asset][vrm]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    LoadedContent Content;
    asset::AssetManager& Assets = Content.Assets;
    const asset::CookedModelEntry* VroidPrefab =
        Assets.FindModelPrefab("engine://models/vroid_sample_a/vroid_sample_a.vrm");
    REQUIRE(VroidPrefab != nullptr);
    bool SawSkinnedMorphedMesh = false;
    bool SawToonMaterial = false;
    bool SawAlphaBlendMaterial = false;
    f32 MaxVroidMorphDeltaSquared = 0.0f;
    for (const asset::CookedModelNodeDescription& Node : VroidPrefab->Nodes) {
        if (Node.MeshLogicalPath.empty()) {
            continue;
        }
        const asset::MeshLease MeshLease = Assets.LoadMeshSync(Node.MeshLogicalPath);
        const asset::MeshAssetPtr Mesh = Assets.GetMesh(MeshLease.Get());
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
            const asset::MaterialLease MaterialLease = Assets.LoadMaterialSync(MaterialKey);
            const asset::MaterialAssetPtr Material = Assets.GetMaterial(MaterialLease.Get());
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
}

TEST_CASE("A cooked MPFB2 human has a humanoid avatar whose rest pose is not a T pose", "[cooker][asset][humanoid]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    LoadedContent Content;
    asset::AssetManager& Assets = Content.Assets;
    const asset::HumanoidAvatarPtr VroidAvatar =
        Assets.FindOrLoadAvatar("engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
    REQUIRE(VroidAvatar != nullptr);
    const asset::CookedModelEntry* CookedMpfbPrefab =
        Assets.FindModelPrefab("engine://models/mpfb2_human/mpfb2_human.glb");
    REQUIRE(CookedMpfbPrefab != nullptr);
    CHECK(CookedMpfbPrefab->SkeletonLogicalPath == "engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    CHECK(CookedMpfbPrefab->AvatarLogicalPath == "engine://models/mpfb2_human/mpfb2_human.glb/avatar");
    CHECK(CookedMpfbPrefab->Nodes.empty());

    const asset::HumanoidAvatarPtr CookedMpfbAvatar =
        Assets.FindOrLoadAvatar("engine://models/mpfb2_human/mpfb2_human.glb/avatar");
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
}

TEST_CASE("An avatar file with wrong value types is refused with a reason", "[asset][humanoid]") {
    using namespace plana;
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
    const core::Result<asset::HumanoidAvatarData> Malformed = asset::HumanoidAvatarFromJsonText(NullTypedJson);
    REQUIRE_FALSE(Malformed.has_value());
    CHECK(Malformed.error().Code == core::ErrorCode::InvalidData);
    CHECK_FALSE(Malformed.error().Message.empty());
}

TEST_CASE("A cooked human clip names its humanoid bones", "[cooker][asset][humanoid]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    LoadedContent Content;
    asset::AssetManager& Assets = Content.Assets;
    const asset::AnimationLease IdleLease =
        Assets.LoadAnimationSync("engine://models/mpfb2_human/mpfb2_human.glb/anim_Idle");
    const asset::AnimationAssetPtr IdleClip = Assets.GetAnimation(IdleLease.Get());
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
}

#if defined(PLANA_HAS_COOKER)
TEST_CASE("A VRM 0.x file cooks to an avatar, toon materials and morph clips", "[cooker][asset][vrm]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::test::ScopedTemporaryDirectory Temporary("plana_vrm0_test");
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
    const core::Result<cooker::GltfCookSummary> Summary =
        cooker::CookGltfFile(Vrm0Path.string(), CookedOutputDirectory.string(), Options);
    if (!Summary) {
        FAIL("VRM 0.x cook error: " << Summary.error().Message);
    }

    LoadedContent Cooked(Temporary.Path);
    asset::AssetManager& TemporaryAssets = Cooked.Assets;
    const asset::HumanoidAvatarPtr Vrm0Avatar = TemporaryAssets.FindOrLoadAvatar("engine://models/vrm0_unit/avatar");
    REQUIRE(Vrm0Avatar != nullptr);
    CHECK(Vrm0Avatar->HasRequiredHumanoidBones());
    CHECK_FALSE(Vrm0Avatar->TurnedToEngineForward);

    // A VRM 0.x model faces -Z like the engine: it is not turned, so LeftUpperArm stays on -X (the character's left).
    const asset::SkeletonLease Vrm0SkeletonLease =
        TemporaryAssets.LoadSkeletonSync("engine://models/vrm0_unit/skeleton");
    const asset::SkeletonAssetPtr Vrm0Skeleton = TemporaryAssets.GetSkeleton(Vrm0SkeletonLease.Get());
    REQUIRE(Vrm0Skeleton != nullptr);
    std::vector<core::Mat4> BindModelMatrices;
    asset::ComputeSkeletonBindModelMatrices(*Vrm0Skeleton, BindModelMatrices);
    const i32 LeftArmJoint = Vrm0Avatar->FindJointIndex(asset::HumanoidBoneId::LeftUpperArm);
    REQUIRE(LeftArmJoint >= 0);
    CHECK(BindModelMatrices[static_cast<usize>(LeftArmJoint)][3].x < -0.10f);

    const asset::ExpressionBindingDescription* Vrm0Happy =
        Vrm0Avatar->FindExpressionPreset(asset::ExpressionPresetId::Happy);
    REQUIRE(Vrm0Happy != nullptr);
    REQUIRE_FALSE(Vrm0Happy->MorphBinds.empty());
    CHECK(Vrm0Happy->MorphBinds[0].MorphTargetIndex == 0);

    const asset::MaterialLease Vrm0MaterialLease = TemporaryAssets.LoadMaterialSync("engine://models/vrm0_unit/mat_0");
    const asset::MaterialAssetPtr Vrm0Material = TemporaryAssets.GetMaterial(Vrm0MaterialLease.Get());
    REQUIRE(Vrm0Material != nullptr);
    CHECK(Vrm0Material->Description.ShadingModel == asset::ShadingModelId::Toon);

    const asset::AnimationLease MorphClipLease =
        TemporaryAssets.LoadAnimationSync("engine://models/vrm0_unit/anim_FaceSmilePulse");
    const asset::AnimationAssetPtr MorphClip = TemporaryAssets.GetAnimation(MorphClipLease.Get());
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
}

TEST_CASE("A skeleton with MPFB2 bone names gets a humanoid avatar and blink morphs", "[cooker][asset][humanoid]") {
    using namespace plana;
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
    PushMpfbJoint("head", JNeck, {0.0f, 0.10f, 0.0f});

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
    PushMpfbJoint("ball_l", JFootL, {0.0f, -0.04f, 0.10f});
    const i32 JThighR = PushMpfbJoint("thigh_r", JPelvis, {-0.10f, -0.05f, 0.0f});
    const i32 JCalfR = PushMpfbJoint("calf_r", JThighR, {0.0f, -0.44f, 0.0f});
    const i32 JFootR = PushMpfbJoint("foot_r", JCalfR, {0.0f, -0.42f, 0.0f});
    PushMpfbJoint("ball_r", JFootR, {0.0f, -0.04f, 0.10f});

    for (const char* Finger : {"thumb", "index", "middle", "ring", "pinky"}) {
        for (const char* Side : {"l", "r"}) {
            const i32 HandParent = (Side[0] == 'l') ? JHandL : JHandR;
            const std::string B1 = std::string(Finger) + "_01_" + Side;
            const std::string B2 = std::string(Finger) + "_02_" + Side;
            const std::string B3 = std::string(Finger) + "_03_" + Side;
            const i32 P1 = PushMpfbJoint(B1.c_str(), HandParent, {0.02f, 0.0f, 0.0f});
            const i32 P2 = PushMpfbJoint(B2.c_str(), P1, {0.02f, 0.0f, 0.0f});
            PushMpfbJoint(B3.c_str(), P2, {0.02f, 0.0f, 0.0f});
        }
    }

    std::unordered_map<usize, u32> IdentityNodeMap;
    for (usize JIndex = 0; JIndex < MpfbSkeleton.Joints.size(); ++JIndex) {
        IdentityNodeMap[JIndex] = static_cast<u32>(JIndex);
    }
    const std::array<cooker::CookedGltfMesh, 1> MpfbMeshes = {{
        {.LogicalPath = "mpfb_test/mesh_0",
         .MorphNames = {"eyeBlinkLeft", "eyeBlinkRight", "mouthSmileLeft", "jawOpen"}},
    }};
    const std::array<i32, 1> MpfbNodeMesh = {0};
    const auto BuildMpfbAvatar = [&](std::span<const cooker::HumanoidBoneOverride> BoneOverrides) {
        return cooker::BuildCookedHumanoidAvatar(
            MpfbSkeleton,
            cooker::VrmExtractedMetadata{},
            IdentityNodeMap,
            MpfbMeshes,
            MpfbNodeMesh,
            false,
            BoneOverrides
        );
    };
    const core::Result<asset::HumanoidAvatarData> MpfbCooked = BuildMpfbAvatar({});
    REQUIRE(MpfbCooked);
    const asset::HumanoidAvatarData& MpfbAvatar = *MpfbCooked;

    CHECK(MpfbAvatar.HasRequiredHumanoidBones());
    CHECK(MpfbAvatar.MappedBoneCount() == 52u);
    CHECK(MpfbAvatar.FindJointIndex(asset::HumanoidBoneId::Hips) == JPelvis);
    CHECK(MpfbAvatar.ReferenceHipsHeightM == Catch::Approx(0.95f));
    const asset::ExpressionBindingDescription* MpfbBlink =
        MpfbAvatar.FindExpressionPreset(asset::ExpressionPresetId::Blink);
    REQUIRE(MpfbBlink != nullptr);
    CHECK(MpfbBlink->MorphBinds.size() == 2u);

    using asset::HumanoidBoneId;
    const auto JointOf = [&MpfbAvatar](HumanoidBoneId Bone) {
        return MpfbAvatar.Bones[static_cast<usize>(Bone)].JointName;
    };
    {
        INFO("naming the bone that was found anyway changes nothing");
        const std::array Overrides{
            cooker::HumanoidBoneOverride{
                .Bone = HumanoidBoneId::LeftHand,
                .JointName = JointOf(HumanoidBoneId::LeftHand)
            },
        };
        const core::Result<asset::HumanoidAvatarData> Named = BuildMpfbAvatar(Overrides);
        REQUIRE(Named);
        CHECK(asset::HumanoidAvatarToJsonText(*Named) == asset::HumanoidAvatarToJsonText(MpfbAvatar));
    }
    {
        INFO("a named joint moves to its new bone and an empty name leaves a bone out");
        const std::array Overrides{
            cooker::HumanoidBoneOverride{
                .Bone = HumanoidBoneId::Chest,
                .JointName = JointOf(HumanoidBoneId::UpperChest)
            },
            cooker::HumanoidBoneOverride{.Bone = HumanoidBoneId::LeftHand, .JointName = ""},
        };
        const core::Result<asset::HumanoidAvatarData> Moved = BuildMpfbAvatar(Overrides);
        REQUIRE(Moved);
        CHECK(Moved->FindJointIndex(HumanoidBoneId::Chest) == MpfbAvatar.FindJointIndex(HumanoidBoneId::UpperChest));
        CHECK(Moved->FindJointIndex(HumanoidBoneId::UpperChest) == -1);
        CHECK(Moved->ListMissingRequiredBones() == std::vector<std::string>{"leftHand"});
    }
    {
        INFO("a name that is no bone of the model fails the cook");
        const std::array Overrides{
            cooker::HumanoidBoneOverride{.Bone = HumanoidBoneId::LeftHand, .JointName = "NoSuchBone"}
        };
        const core::Result<asset::HumanoidAvatarData> Refused = BuildMpfbAvatar(Overrides);
        REQUIRE_FALSE(Refused);
        CHECK(Refused.error().Message.find("humanoid_bones.leftHand names 'NoSuchBone'") != std::string::npos);
    }
}
#endif

TEST_CASE("Standard mannequin matches the standard humanoid spec", "[cooker][asset][humanoid][standard-humanoid]") {
    using namespace plana;

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const auto CheckHumanoidBones = [](const asset::HumanoidAvatarData& Avatar, const char* Label) {
        CHECK(Avatar.HasRequiredHumanoidBones());
        for (usize BoneIndex = 0; BoneIndex < asset::HumanoidBoneCount; ++BoneIndex) {
            const auto Bone = static_cast<asset::HumanoidBoneId>(BoneIndex);
            const bool ExpectedMissing = Bone == asset::HumanoidBoneId::LeftEye ||
                Bone == asset::HumanoidBoneId::RightEye || Bone == asset::HumanoidBoneId::Jaw;
            INFO(Label << " bone " << asset::HumanoidBoneIdToVrmName(Bone));
            CHECK(Avatar.Bones[BoneIndex].IsMapped() != ExpectedMissing);
        }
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

    const asset::HumanoidAvatarPtr Avatar =
        Assets.FindOrLoadAvatar("engine://models/ual_mannequin/ual_mannequin.glb/avatar");
    REQUIRE(Avatar != nullptr);
    CheckHumanoidBones(*Avatar, "mannequin");
    const asset::MeshLease MeshLease = Assets.LoadMeshSync("engine://models/ual_mannequin/ual_mannequin.glb/mesh_0");
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(MeshLease.Get());
    REQUIRE(Mesh != nullptr);
    CHECK((Mesh->Header.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u);
    CHECK(Mesh->MaterialSlotPaths.size() == 2u);
    const f32 HeightM = Mesh->Header.BoundsMax[1] - Mesh->Header.BoundsMin[1];
    CHECK(std::abs(Mesh->Header.BoundsMin[1]) < 0.02f);
    CHECK(std::abs(HeightM - 1.75f) < 0.02f);

    const asset::HumanoidAvatarPtr ClipAvatar =
        Assets.FindOrLoadAvatar("engine://models/mpfb2_human/mpfb2_human.glb/avatar");
    REQUIRE(ClipAvatar != nullptr);
    CheckHumanoidBones(*ClipAvatar, "animation skeleton");
    const asset::CookedModelEntry* ClipModel = Assets.FindModelPrefab("engine://models/mpfb2_human/mpfb2_human.glb");
    REQUIRE(ClipModel != nullptr);
    CHECK(ClipModel->Nodes.empty());

    for (const char* Clip :
         {"engine://models/mpfb2_human/mpfb2_human.glb/anim_Idle",
          "engine://models/mpfb2_human/mpfb2_human.glb/anim_WalkFwd",
          "engine://models/mpfb2_human/mpfb2_human.glb/anim_RunFwd",
          "engine://models/mpfb2_human/mpfb2_human.glb/anim_Jump"}) {
        INFO("clip " << Clip);
        const asset::AnimationLease ClipHandle = Assets.LoadAnimationSync(Clip);
        CHECK(Assets.GetAnimation(ClipHandle.Get()) != nullptr);
    }

    const physics::CharacterControllerComponent Character{};
    const f32 CapsuleHeightM = 2.0f * (Character.CapsuleRadiusM + Character.StandingCapsuleHalfHeightM);
    CHECK(CapsuleHeightM >= HeightM);
    CHECK(CapsuleHeightM <= HeightM + 0.15f);

    Assets.Shutdown();
    Jobs.Shutdown();
}
