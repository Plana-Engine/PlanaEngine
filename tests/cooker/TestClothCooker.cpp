#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <map>
#include <utility>
#include <vector>

#include "TestSkirt.h"
#include "plana/asset/AssetTypes.h"
#include "plana/cooker/ClothCooker.h"

using namespace plana;

TEST_CASE("A skirt that spring bone strands move all around becomes cloth", "[cooker][cloth]") {
    test::Skirt Skirt(6);
    const std::vector<asset::SkinnedVertexBinary> BoneSkin = Skirt.Skin;
    const asset::ClothAssetData Cloth = Skirt.Cook();
    REQUIRE(Cloth.Vertices.size() == Skirt.Vertices.size());
    CHECK(Cloth.Indices.size() == Skirt.Indices.size());

    const usize FirstClothJoint = Skirt.Skeleton.Joints.size();
    for (usize Vertex = 0; Vertex < Skirt.Vertices.size(); ++Vertex) {
        const asset::SkinnedVertexBinary& Skin = Skirt.Skin[Vertex];
        const f32 HeightM = Skirt.Vertices[Vertex].Position[1];
        if (HeightM == test::Skirt::TopM) {
            CHECK(Skin.JointIndices == BoneSkin[Vertex].JointIndices);
            continue;
        }
        const std::ptrdiff_t Heaviest = std::ranges::max_element(Skin.WeightsUnorm16) - Skin.WeightsUnorm16.begin();
        CHECK(Skin.WeightsUnorm16[static_cast<usize>(Heaviest)] > 65000u);
        const usize Follows = Skin.JointIndices[static_cast<usize>(Heaviest)];
        REQUIRE(Follows >= FirstClothJoint);
        const asset::ClothVertexBinary& Particle = Cloth.Vertices[Follows - FirstClothJoint];
        CHECK(Particle.PositionM == Skirt.Vertices[Vertex].Position);
        CHECK(Particle.HangingLengthM == Catch::Approx(test::Skirt::TopM - HeightM).margin(1e-4));
        CHECK(Particle.Skin.JointIndices == BoneSkin[Vertex].JointIndices);
    }
}

TEST_CASE("Ribbons and hair stay with the spring bones", "[cooker][cloth]") {
    test::Skirt Ribbon(2);
    CHECK(Ribbon.Cook().IsEmpty());
    test::Skirt Hair(6, "Head");
    const std::vector<asset::SkinnedVertexBinary> BoneSkin = Hair.Skin;
    CHECK(Hair.Cook().IsEmpty());
    CHECK(
        std::ranges::equal(
            Hair.Skin,
            BoneSkin,
            {},
            &asset::SkinnedVertexBinary::JointIndices,
            &asset::SkinnedVertexBinary::JointIndices
        )
    );
}

TEST_CASE("A lining and a pocket follow the cloth beside them", "[cooker][cloth]") {
    test::Skirt Skirt(6);
    const auto OuterCount = static_cast<u32>(Skirt.Vertices.size());
    const usize OuterIndices = Skirt.Indices.size();
    for (u32 Vertex = 0; Vertex < OuterCount; ++Vertex) {
        asset::PbrStaticVertex Inner = Skirt.Vertices[Vertex];
        Inner.Position[0] *= 0.95f;
        Inner.Position[2] *= 0.95f;
        Inner.Normal = {-Inner.Normal[0], 0.0f, -Inner.Normal[2]};
        Skirt.Vertices.push_back(Inner);
        Skirt.Skin.push_back(Skirt.Skin[Vertex]);
    }
    for (usize First = 0; First < OuterIndices; First += 3) {
        Skirt.Indices.insert(
            Skirt.Indices.end(),
            {OuterCount + Skirt.Indices[First],
             OuterCount + Skirt.Indices[First + 2],
             OuterCount + Skirt.Indices[First + 1]}
        );
    }
    const asset::ClothAssetData Cloth = Skirt.Cook();
    CHECK(Cloth.Vertices.size() == OuterCount);
    const usize FirstClothJoint = Skirt.Skeleton.Joints.size();
    for (usize Vertex = OuterCount; Vertex < Skirt.Vertices.size(); ++Vertex) {
        if (Skirt.Vertices[Vertex].Position[1] < test::Skirt::TopM) {
            CHECK(Skirt.Skin[Vertex].JointIndices[0] >= FirstClothJoint);
        }
    }
}

TEST_CASE("Cloth knows the clothes under it", "[cooker][cloth]") {
    // The waist lies on the cloth, not under it, however the skirt's corners round.
    for (u32 StrandCount = 4; StrandCount <= 12; ++StrandCount) {
        CAPTURE(StrandCount);
        CHECK(test::Skirt(StrandCount).Cook().Underlay.empty());
    }

    test::Skirt Covered(6);
    const auto OuterCount = static_cast<u32>(Covered.Vertices.size());
    const std::vector<u32> OuterIndices = Covered.Indices;
    for (u32 Vertex = 0; Vertex < OuterCount; ++Vertex) {
        asset::PbrStaticVertex Inner = Covered.Vertices[Vertex];
        Inner.Position[0] *= 0.9f;
        Inner.Position[2] *= 0.9f;
        Covered.Vertices.push_back(Inner);
        Covered.Skin.push_back({.JointIndices = {0, 0, 0, 0}, .WeightsUnorm16 = {65535, 0, 0, 0}});
    }
    for (const u32 Corner : OuterIndices) {
        Covered.Indices.push_back(OuterCount + Corner);
    }
    const asset::ClothAssetData Cloth = Covered.Cook();
    CHECK(Cloth.Underlay.size() > OuterCount / 2u);
    for (const asset::ClothUnderlayBinary& Under : Cloth.Underlay) {
        CHECK(Under.GapM == Catch::Approx(test::Skirt::RadiusM * 0.1f).margin(0.003));
        CHECK(Under.Skin.JointIndices[0] == 0u);
    }
}

TEST_CASE("Triangles on the cloth are split flat and without gaps", "[cooker][cloth]") {
    test::Skirt Skirt(6);
    const asset::ClothAssetData Cloth = Skirt.Cook();
    cooker::RawMeshCookInput Mesh;
    Mesh.Vertices = Skirt.Vertices;
    Mesh.SkinVertices = Skirt.Skin;
    Mesh.Indices = Skirt.Indices;
    Mesh.Submeshes = {{.FirstIndex = 0, .IndexCount = static_cast<u32>(Mesh.Indices.size()), .MaterialSlot = 0}};
    const auto AreaM2 = [&Mesh] {
        f32 Sum = 0.0f;
        for (usize First = 0; First < Mesh.Indices.size(); First += 3) {
            const auto At = [&](usize Corner) {
                const std::array<f32, 3>& Place = Mesh.Vertices[Mesh.Indices[First + Corner]].Position;
                return core::Vec3{Place[0], Place[1], Place[2]};
            };
            Sum += 0.5f * glm::length(glm::cross(At(1) - At(0), At(2) - At(0)));
        }
        return Sum;
    };
    const f32 BeforeM2 = AreaM2();
    const auto FirstClothJoint = static_cast<u32>(Skirt.Skeleton.Joints.size());
    cooker::SplitAlongCloth(Cloth, FirstClothJoint, Mesh);
    CHECK(Mesh.Vertices.size() > 4u * Skirt.Vertices.size());
    CHECK(AreaM2() == Catch::Approx(BeforeM2).epsilon(1e-4));
    CHECK(Mesh.Submeshes.front().IndexCount == Mesh.Indices.size());

    std::map<std::pair<u32, u32>, u32> TrianglesOnSide;
    for (usize At = 0; At < Mesh.Indices.size(); ++At) {
        const u32 From = Mesh.Indices[At];
        const u32 To = Mesh.Indices[At % 3u == 2u ? At - 2u : At + 1u];
        ++TrianglesOnSide[std::minmax(From, To)];
    }
    for (const auto& [Side, Count] : TrianglesOnSide) {
        const f32 HeightM = Mesh.Vertices[Side.first].Position[1];
        CHECK((Count == 2u || HeightM == test::Skirt::TopM || HeightM == Catch::Approx(test::Skirt::HemM)));
    }
}
