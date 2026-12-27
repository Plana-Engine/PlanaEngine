#include <catch2/catch_test_macros.hpp>

#include "plana/asset/AssetManager.h"
#include "plana/physics/CharacterComponents.h"

TEST_CASE("The default character capsule is a little taller than the standard mannequin", "[physics][humanoid]") {
    using namespace plana;
    asset::AssetManager Assets;
    // To port: Assets reads the engine content that the cooker made (tools/cooker/tests/all/humanoid.rs).
    const asset::MeshLease MeshHandle = Assets.LoadMeshSync("engine://models/ual_mannequin/ual_mannequin.glb/mesh_0");
    const asset::MeshAssetPtr Mesh = Assets.TryGetMesh(MeshHandle.Get());
    REQUIRE(Mesh != nullptr);
    const f32 HeightM = Mesh->Header.BoundsMax[1] - Mesh->Header.BoundsMin[1];

    const physics::CharacterControllerComponent Character{};
    const f32 CapsuleHeightM = 2.0f * (Character.CapsuleRadiusM + Character.StandingCylinderHalfHeightM);
    CHECK(CapsuleHeightM >= HeightM);
    CHECK(CapsuleHeightM <= HeightM + 0.15f);
}
