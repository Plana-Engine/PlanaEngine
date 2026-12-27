#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/JobPool.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/cooker/GltfCooker.h"
#endif

#if defined(PLANA_HAS_COOKER)

namespace {

using namespace plana;

// A glTF of skinned meshes whose vertices all follow joint 0 of their skin.
class SkinnedGltf final {
public:
    void AddMesh(std::span<const core::Vec3> Positions) {
        const std::vector<core::Vec3> Normals(Positions.size(), core::Vec3{0.0f, 0.0f, 1.0f});
        std::vector<u16> Joints(Positions.size() * 4u, u16{0});
        std::vector<core::Vec4> Weights(Positions.size(), core::Vec4{1.0f, 0.0f, 0.0f, 0.0f});
        Meshes.PushBack(
            {{"primitives",
              core::Json::MakeArray({core::Json{
                  {"attributes",
                   {{"POSITION", AddAccessor(Positions, FloatComponent, "VEC3", Positions.size())},
                    {"NORMAL",
                     AddAccessor(std::span<const core::Vec3>(Normals), FloatComponent, "VEC3", Normals.size())},
                    {"JOINTS_0",
                     AddAccessor(std::span<const u16>(Joints), UnsignedShortComponent, "VEC4", Weights.size())},
                    {"WEIGHTS_0",
                     AddAccessor(std::span<const core::Vec4>(Weights), FloatComponent, "VEC4", Weights.size())}}},
              }})}}
        );
    }

    [[nodiscard]] usize AddMatrices(std::span<const core::Mat4> Matrices) {
        return AddAccessor(Matrices, FloatComponent, "MAT4", Matrices.size());
    }

    void Save(const std::filesystem::path& Path, core::Json Nodes, core::Json SceneNodes, core::Json Skins) const {
        std::filesystem::create_directories(Path.parent_path());
        std::filesystem::path BinPath = Path;
        BinPath.replace_extension(".bin");
        std::ofstream(BinPath, std::ios::binary)
            .write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
        std::ofstream(Path) << core::ToCompactJsonText({
            {"asset", {{"version", "2.0"}}},
            {"buffers",
             core::Json::MakeArray({core::Json{{"uri", BinPath.filename().string()}, {"byteLength", Bytes.size()}}})},
            {"bufferViews", BufferViews},
            {"accessors", Accessors},
            {"meshes", Meshes},
            {"nodes", std::move(Nodes)},
            {"skins", std::move(Skins)},
            {"scene", 0},
            {"scenes", core::Json::MakeArray({core::Json{{"nodes", std::move(SceneNodes)}}})},
        });
    }

private:
    static constexpr u32 FloatComponent = 5126;
    static constexpr u32 UnsignedShortComponent = 5123;

    template <typename ElementType>
    [[nodiscard]] usize AddAccessor(
        std::span<const ElementType> Data,
        u32 ComponentType,
        std::string_view Type,
        usize Count
    ) {
        const std::span<const std::byte> Raw = std::as_bytes(Data);
        const usize Index = Accessors.Size();
        BufferViews.PushBack({{"buffer", 0}, {"byteOffset", Bytes.size()}, {"byteLength", Raw.size()}});
        Accessors.PushBack({{"bufferView", Index}, {"componentType", ComponentType}, {"count", Count}, {"type", Type}});
        Bytes.insert(Bytes.end(), Raw.begin(), Raw.end());
        return Index;
    }

    std::vector<std::byte> Bytes;
    core::Json BufferViews = core::Json::MakeArray();
    core::Json Accessors = core::Json::MakeArray();
    core::Json Meshes = core::Json::MakeArray();
};

[[nodiscard]] core::Json SkinOfJoint(usize JointNode, usize InverseBindAccessor) {
    return {
        {"joints", {JointNode}},
        {"inverseBindMatrices", InverseBindAccessor},
    };
}

struct RestingVertices {
    std::vector<core::Vec3> Positions;
    std::vector<core::Vec3> Normals;
};

[[nodiscard]] core::Mat4 LocalMatrix(const asset::SkeletonJointDescription& Joint) {
    return glm::translate(core::Mat4{1.0f}, Joint.BindTranslation) * glm::mat4_cast(Joint.BindRotation) *
        glm::scale(core::Mat4{1.0f}, Joint.BindScale);
}

// Where the renderer draws the mesh while its skeleton rests.
[[nodiscard]] RestingVertices SkinAtRest(const asset::MeshAssetData& Mesh, const asset::SkeletonAssetData& Skeleton) {
    std::vector<core::Mat4> Globals;
    for (const asset::SkeletonJointDescription& Joint : Skeleton.Joints) {
        const core::Mat4 Local = LocalMatrix(Joint);
        Globals.push_back(Joint.ParentIndex < 0 ? Local : Globals[static_cast<usize>(Joint.ParentIndex)] * Local);
    }
    RestingVertices Resting;
    for (usize Index = 0; Index < Mesh.Vertices.size(); ++Index) {
        const u16 Joint = Mesh.SkinVertices[Index].JointIndices[0];
        const core::Mat4 Skin = Globals[Joint] * Skeleton.Joints[Joint].InverseBindMatrix;
        const auto& Position = Mesh.Vertices[Index].Position;
        const auto& Normal = Mesh.Vertices[Index].Normal;
        Resting.Positions.emplace_back(Skin * core::Vec4{Position[0], Position[1], Position[2], 1.0f});
        Resting.Normals.push_back(glm::normalize(core::Mat3(Skin) * core::Vec3{Normal[0], Normal[1], Normal[2]}));
    }
    return Resting;
}

class CookedModel final {
public:
    explicit CookedModel(const std::filesystem::path& ContentRoot) {
        cooker::GltfCookOptions Options;
        Options.LogicalPrefix = "engine://models/figure";
        Options.GenerateLods = false;
        const core::Result<cooker::GltfCookSummary> Cooked = cooker::CookGltfFile(
            platform::PathToUtf8(ContentRoot / "figure.gltf"),
            platform::PathToUtf8(ContentRoot / "cooked"),
            Options
        );
        if (!Cooked) {
            FAIL(Cooked.error().Message);
        }
        Files.Initialize(platform::VfsConfig{.CustomContentRoot = platform::PathToUtf8(ContentRoot)});
        Jobs.Initialize(2);
        REQUIRE(Assets.Initialize(Files, Jobs, "cooked/asset_manifest.json"));
    }
    ~CookedModel() {
        Assets.Shutdown();
        Jobs.Shutdown();
    }
    CookedModel(const CookedModel&) = delete;
    CookedModel& operator=(const CookedModel&) = delete;

    [[nodiscard]] asset::MeshAssetPtr GetMesh(std::string_view Name) {
        MeshLeases.push_back(Assets.LoadMeshSync("engine://models/figure/" + std::string(Name)));
        const asset::MeshAssetPtr Mesh = Assets.TryGetMesh(MeshLeases.back().Get());
        REQUIRE(Mesh != nullptr);
        REQUIRE(Mesh->HasSkinning());
        return Mesh;
    }
    [[nodiscard]] asset::SkeletonAssetPtr GetSkeleton(std::string_view Name) {
        SkeletonLeases.push_back(Assets.LoadSkeletonSync("engine://models/figure/" + std::string(Name)));
        const asset::SkeletonAssetPtr Skeleton = Assets.TryGetSkeleton(SkeletonLeases.back().Get());
        REQUIRE(Skeleton != nullptr);
        return Skeleton;
    }

private:
    platform::VirtualFileSystem Files;
    core::JobPool Jobs;
    asset::AssetManager Assets;
    std::vector<asset::MeshLease> MeshLeases;
    std::vector<asset::SkeletonLease> SkeletonLeases;
};

// A glTF model looks along +Z, an engine model along -Z.
[[nodiscard]] core::Vec3 InEngineFrame(const core::Vec3& Gltf) {
    return {-Gltf.x, Gltf.y, -Gltf.z};
}

[[nodiscard]] bool IsNear(const core::Vec3& Actual, const core::Vec3& Expected) {
    return glm::length(Actual - Expected) <= 1e-4f;
}

}  // namespace

TEST_CASE("A skinned mesh is cooked in metres whatever unit its file stores the vertices in", "[cooker][skinning]") {
    // The armature scales the stored vertices up or down to the same 1.7 m figure.
    for (const f32 ArmatureScale : {1.0f, 100.0f, 0.01f}) {
        CAPTURE(ArmatureScale);
        const test::ScopedTemporaryDirectory Content("plana_skinned_units");
        const std::vector<core::Vec3> Figure{{-0.3f, 0.0f, 0.0f}, {0.3f, 0.0f, 0.0f}, {0.0f, 1.7f, 0.0f}};
        std::vector<core::Vec3> Stored = Figure;
        for (core::Vec3& Position : Stored) {
            Position /= ArmatureScale;
        }
        SkinnedGltf Gltf;
        Gltf.AddMesh(Stored);
        const std::vector<core::Mat4> InverseBinds{core::Mat4{1.0f}};
        const usize InverseBind = Gltf.AddMatrices(InverseBinds);
        Gltf.Save(
            Content.Path / "figure.gltf",
            core::Json::MakeArray({
                {{"name", "Armature"}, {"scale", {ArmatureScale, ArmatureScale, ArmatureScale}}, {"children", {1}}},
                {{"name", "Bone"}},
                {{"name", "Body"}, {"mesh", 0}, {"skin", 0}},
            }),
            {0, 2},
            core::Json::MakeArray({SkinOfJoint(1, InverseBind)})
        );

        CookedModel Model(Content.Path);
        const asset::MeshAssetPtr Mesh = Model.GetMesh("mesh_0");
        const RestingVertices Resting = SkinAtRest(*Mesh, *Model.GetSkeleton("skeleton"));
        REQUIRE(Resting.Positions.size() == Figure.size());
        for (usize Index = 0; Index < Figure.size(); ++Index) {
            CHECK(IsNear(Resting.Positions[Index], InEngineFrame(Figure[Index])));
            CHECK(IsNear(Resting.Normals[Index], InEngineFrame({0.0f, 0.0f, 1.0f})));
        }
        // Culling, framing and shadows measure the figure by these.
        CHECK(Mesh->Header.BoundsMin[0] == Catch::Approx(-0.3f));
        CHECK(Mesh->Header.BoundsMax[1] == Catch::Approx(1.7f));
        CHECK(Mesh->Header.BoundingSphere[3] > 0.85f);
        CHECK(Mesh->Header.BoundingSphere[3] < 2.0f);  // Skinned meshes leave room for the pose.
    }
}

TEST_CASE("Every skin of a model keeps its own inverse bind matrices", "[cooker][skinning]") {
    const test::ScopedTemporaryDirectory Content("plana_skinned_two_skins");
    const std::vector<core::Vec3> Triangle{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
    SkinnedGltf Gltf;
    Gltf.AddMesh(Triangle);
    Gltf.AddMesh(Triangle);
    // The second mesh is stored lying down and one metre lower than the pose the bone holds it in.
    const core::Mat4 StandUp = glm::translate(core::Mat4{1.0f}, core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::rotate(core::Mat4{1.0f}, glm::radians(90.0f), core::Axis::Right);
    const std::vector<core::Mat4> FirstInverseBinds{core::Mat4{1.0f}};
    const std::vector<core::Mat4> SecondInverseBinds{StandUp};
    const usize First = Gltf.AddMatrices(FirstInverseBinds);
    const usize Second = Gltf.AddMatrices(SecondInverseBinds);
    Gltf.Save(
        Content.Path / "figure.gltf",
        core::Json::MakeArray({
            {{"name", "Bone"}},
            {{"name", "Body"}, {"mesh", 0}, {"skin", 0}},
            {{"name", "Coat"}, {"mesh", 1}, {"skin", 1}},
        }),
        {0, 1, 2},
        core::Json::MakeArray({SkinOfJoint(0, First), SkinOfJoint(0, Second)})
    );

    CookedModel Model(Content.Path);
    const RestingVertices Body = SkinAtRest(*Model.GetMesh("mesh_0"), *Model.GetSkeleton("skeleton_0"));
    const RestingVertices Coat = SkinAtRest(*Model.GetMesh("mesh_1"), *Model.GetSkeleton("skeleton_1"));
    REQUIRE(Body.Positions.size() == Triangle.size());
    REQUIRE(Coat.Positions.size() == Triangle.size());
    for (usize Index = 0; Index < Triangle.size(); ++Index) {
        CHECK(IsNear(Body.Positions[Index], InEngineFrame(Triangle[Index])));
        CHECK(IsNear(Coat.Positions[Index], InEngineFrame(core::Vec3(StandUp * core::Vec4(Triangle[Index], 1.0f)))));
        CHECK(IsNear(Coat.Normals[Index], {0.0f, -1.0f, 0.0f}));
    }
}

TEST_CASE("A skin without inverse bind matrices uses identity ones", "[cooker][skinning]") {
    const test::ScopedTemporaryDirectory Content("plana_skinned_identity");
    const std::vector<core::Vec3> Triangle{{0.0f, 0.0f, 0.0f}, {1.0f, 0.0f, 0.0f}, {0.0f, 1.0f, 0.0f}};
    SkinnedGltf Gltf;
    Gltf.AddMesh(Triangle);
    Gltf.Save(
        Content.Path / "figure.gltf",
        core::Json::MakeArray({
            {{"name", "Bone"}, {"translation", {0.0, 1.0, 0.0}}},
            {{"name", "Body"}, {"mesh", 0}, {"skin", 0}},
        }),
        {0, 1},
        core::Json::MakeArray({core::Json{{"joints", {0}}}})
    );

    CookedModel Model(Content.Path);
    const RestingVertices Body = SkinAtRest(*Model.GetMesh("mesh_0"), *Model.GetSkeleton("skeleton"));
    REQUIRE(Body.Positions.size() == Triangle.size());
    for (usize Index = 0; Index < Triangle.size(); ++Index) {
        CHECK(IsNear(Body.Positions[Index], InEngineFrame(Triangle[Index] + core::Vec3{0.0f, 1.0f, 0.0f})));
    }
}

#endif
