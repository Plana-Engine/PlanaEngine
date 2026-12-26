#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <vector>

#include "TestSkirt.h"
#include "plana/asset/AssetTypes.h"
#include "plana/core/Math.h"
#include "plana/physics/ClothSolver.h"

using namespace plana;

namespace {

struct Worn {
    asset::SkeletonAssetPtr Skeleton;
    std::vector<core::Mat4> ModelMatrices;
    std::vector<core::Mat4> SkinningMatrices;
    physics::ClothState State;
    std::vector<core::Mat4> Matrices;

    Worn() {
        test::Skirt Skirt(6);
        auto Made = std::make_shared<asset::SkeletonAssetData>(Skirt.Skeleton);
        Made->Cloth = Skirt.Cook();
        asset::ComputeSkeletonBindModelMatrices(*Made, ModelMatrices);
        SkinningMatrices.assign(ModelMatrices.size(), core::Mat4{1.0f});
        Matrices.resize(Made->Cloth.Vertices.size());
        Skeleton = std::move(Made);
    }

    void Step(const physics::ClothSolver& Solver, physics::ClothStepInput Input = {}, u32 Ticks = 1) {
        Input.DeltaSec = 1.0f / 60.0f;
        Input.ModelMatrices = ModelMatrices;
        Input.SkinningMatrices = SkinningMatrices;
        for (u32 Tick = 0; Tick < Ticks; ++Tick) {
            Solver.Step(Input, State, Matrices);
        }
    }

    [[nodiscard]] core::Vec3 PlaceM(usize Vertex) const {
        const std::array<f32, 3>& Bind = Skeleton->Cloth.Vertices[Vertex].PositionM;
        return core::Vec3{Matrices[Vertex] * core::Vec4{Bind[0], Bind[1], Bind[2], 1.0f}};
    }

    // The middle of the part of the hem that is on this side of the body.
    [[nodiscard]] core::Vec3 HemM(const core::Vec3& Side) const {
        core::Vec3 SumM{0.0f};
        f32 Count = 0.0f;
        for (usize Vertex = 0; Vertex < Matrices.size(); ++Vertex) {
            const std::array<f32, 3>& Bind = Skeleton->Cloth.Vertices[Vertex].PositionM;
            const f32 Out = glm::dot(core::Vec3{Bind[0], 0.0f, Bind[2]}, Side);
            if (Bind[1] < test::Skirt::HemM + 0.01f && Out > test::Skirt::RadiusM * 0.5f) {
                SumM += PlaceM(Vertex);
                Count += 1.0f;
            }
        }
        return SumM / Count;
    }
};

}  // namespace

TEST_CASE("Cloth keeps its shape without a force and hangs below what it is sewn to", "[physics][cloth]") {
    Worn Cloth;
    const physics::ClothSolver Solver(Cloth.Skeleton, {});
    Cloth.Step(Solver, {.GravityMps2 = core::Vec3{0.0f}}, 30);
    f32 MovedM = 0.0f;
    for (usize Vertex = 0; Vertex < Cloth.Matrices.size(); ++Vertex) {
        const std::array<f32, 3>& Bind = Cloth.Skeleton->Cloth.Vertices[Vertex].PositionM;
        MovedM = std::max(MovedM, glm::distance(Cloth.PlaceM(Vertex), core::Vec3{Bind[0], Bind[1], Bind[2]}));
    }
    CHECK(MovedM < 1e-3f);

    Cloth.Step(Solver, {}, 120);
    for (usize Vertex = 0; Vertex < Cloth.Matrices.size(); ++Vertex) {
        if (Cloth.Skeleton->Cloth.Vertices[Vertex].HangingLengthM == 0.0f) {
            CHECK(Cloth.PlaceM(Vertex).y == Catch::Approx(test::Skirt::TopM).margin(1e-4));
        }
    }
    CHECK(Cloth.HemM(core::Axis::Right).y == Catch::Approx(test::Skirt::HemM).margin(0.03));
}

TEST_CASE(
    "Cloth trails behind a body that moves off and flies with the wind, but not into the body",
    "[physics][cloth]"
) {
    Worn Cloth;
    const physics::ClothSolver Solver(Cloth.Skeleton, {});
    Cloth.Step(Solver, {}, 30);
    const f32 BehindM = Cloth.HemM(-core::Axis::Right).x;
    const f32 AheadM = Cloth.HemM(core::Axis::Right).x;
    Cloth.Step(Solver, {.EntityMoveM = core::Vec3{0.05f, 0.0f, 0.0f}}, 20);
    CHECK(Cloth.HemM(-core::Axis::Right).x < BehindM - 0.003f);
    CHECK(Cloth.HemM(core::Axis::Right).x > AheadM - 0.02f);

    Worn InWind;
    InWind.Step(Solver, {.WindMps = core::Vec3{4.0f, 0.0f, 0.0f}}, 60);
    CHECK(InWind.HemM(core::Axis::Right).x > AheadM + 0.008f);
}

TEST_CASE("A leg pushes the cloth out of its way", "[physics][cloth]") {
    Worn Cloth;
    constexpr f32 LegRadiusM = 0.08f;
    const core::Vec3 KneeM{0.0f, -0.4f, -0.2f};
    const physics::ClothSolver Solver(
        Cloth.Skeleton,
        {{.Joint = 0,
          .StartM = {0.0f, 0.0f, 0.0f},
          .EndM = KneeM,
          .StartRadiusM = LegRadiusM,
          .EndRadiusM = LegRadiusM}}
    );
    Cloth.Step(Solver, {}, 60);
    f32 DeepestM = 0.0f;
    for (usize Vertex = 0; Vertex < Cloth.Matrices.size(); ++Vertex) {
        const core::Vec3 FromHipM = Cloth.PlaceM(Vertex) - core::Vec3{0.0f, test::Skirt::TopM, 0.0f};
        const f32 Along = std::clamp(glm::dot(FromHipM, KneeM) / glm::dot(KneeM, KneeM), 0.0f, 1.0f);
        DeepestM = std::max(DeepestM, LegRadiusM - glm::distance(FromHipM, KneeM * Along));
    }
    CHECK(DeepestM < 0.01f);
}

TEST_CASE("Cloth stays outside the clothes under it", "[physics][cloth]") {
    Worn Cloth;
    auto Made = std::make_shared<asset::SkeletonAssetData>(*Cloth.Skeleton);
    Made->Cloth.Underlay = {{.PositionM = {0.18f, 0.7f, 0.0f}, .GapM = 0.02f, .Normal = {1.0f, 0.0f, 0.0f}}};
    Made->Cloth.Underlay.front().Skin = {.JointIndices = {1, 0, 0, 0}, .WeightsUnorm16 = {65535, 0, 0, 0}};
    Cloth.Skeleton = Made;
    const physics::ClothSolver Solver(Cloth.Skeleton, {});
    Cloth.SkinningMatrices[1] = glm::translate(core::Mat4{1.0f}, core::Vec3{0.05f, 0.0f, 0.0f});
    Cloth.Step(Solver, {}, 30);
    f32 FarthestM = 0.0f;
    for (usize Vertex = 0; Vertex < Cloth.Matrices.size(); ++Vertex) {
        FarthestM = std::max(FarthestM, Cloth.PlaceM(Vertex).x);
    }
    CHECK(FarthestM > 0.23f);
}

TEST_CASE("Cloth goes on the same from a copied state", "[physics][cloth][determinism]") {
    Worn Cloth;
    const physics::ClothSolver Solver(Cloth.Skeleton, {});
    const physics::ClothStepInput Wind{.EntityMoveM = {0.01f, 0.0f, 0.02f}, .WindMps = {2.0f, 0.0f, 1.0f}};
    Cloth.Step(Solver, Wind, 20);
    Worn Copy = Cloth;
    Cloth.Step(Solver, Wind, 20);
    Copy.Step(Solver, {.WindMps = {-9.0f, 0.0f, 0.0f}}, 0);
    Copy.Step(Solver, Wind, 20);
    CHECK(Cloth.State.PositionsM == Copy.State.PositionsM);
    CHECK(Cloth.State.VelocitiesMps == Copy.State.VelocitiesMps);
}
