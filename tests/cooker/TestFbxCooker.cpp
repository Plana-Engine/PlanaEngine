#if defined(PLANA_HAS_COOKER)
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>

#include "TestConsoleSilence.h"
#include "TestFbxFile.h"
#include "TestPaths.h"
#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"

namespace {

using namespace plana;

}  // namespace

TEST_CASE("An FBX character cooks into meters, Y up, in its bind pose, with its clip and morph", "[cooker]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Temporary("plana_fbx_cook_test");
    const std::filesystem::path Fbx = Temporary.Path / "walk.fbx";
    std::ofstream(Fbx) << test::CharacterFbx;
    // The path in the file is another computer's; the image is found by its name.
    std::filesystem::create_directories(Temporary.Path / "textures");
    std::filesystem::copy_file(
        test::GetContentDirectory() / "particles" / "textures" / "leaf.png",
        Temporary.Path / "textures" / "cloth.png"
    );
    const core::Result<cooker::GltfCookSummary> Summary = cooker::CookGltfFile(
        Fbx.string(),
        (Temporary.Path / "cooked").string(),
        {.ForceRecook = true, .LogicalPrefix = "engine://models/walk"}
    );
    INFO((Summary ? std::string() : Summary.error().Message));
    REQUIRE(Summary);
    CHECK(Summary->MeshesCooked == 1u);
    CHECK(Summary->SkeletonsCooked == 1u);
    CHECK(Summary->TexturesCooked == 1u);
    CHECK(Summary->AnimationsCooked == 1u);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    const asset::SkeletonLease SkeletonLease = Assets.LoadSkeletonSync("engine://models/walk/skeleton");
    const asset::SkeletonAssetPtr Skeleton = Assets.GetSkeleton(SkeletonLease.Get());
    REQUIRE(Skeleton != nullptr);
    REQUIRE(Skeleton->Joints.size() == 2u);
    std::vector<core::Mat4> Bind;
    asset::ComputeSkeletonBindModelMatrices(*Skeleton, Bind);
    const i32 Hips = Skeleton->FindJointIndexByName("Hips");
    const i32 Spine = Skeleton->FindJointIndexByName("Spine");
    REQUIRE(Hips >= 0);
    REQUIRE(Spine >= 0);
    CHECK(Bind[static_cast<usize>(Hips)][3].y == Catch::Approx(1.0f));
    CHECK(Bind[static_cast<usize>(Spine)][3].y == Catch::Approx(1.5f));
    CHECK(Bind[static_cast<usize>(Spine)][3].z == Catch::Approx(0.0f).margin(1e-5));

    const asset::MeshLease MeshLease = Assets.LoadMeshSync("engine://models/walk/mesh_0");
    const asset::MeshAssetPtr Mesh = Assets.GetMesh(MeshLease.Get());
    REQUIRE(Mesh != nullptr);
    CHECK(Mesh->Header.BoundsMin[1] == Catch::Approx(1.0f));
    CHECK(Mesh->Header.BoundsMax[1] == Catch::Approx(2.0f));
    CHECK(Mesh->Header.BoundsMax[0] == Catch::Approx(0.1f));

    // Mixamo calls every clip mixamo.com, so the file names it.
    const asset::AnimationLease ClipLease = Assets.LoadAnimationSync("engine://models/walk/anim_walk");
    const asset::AnimationAssetPtr Clip = Assets.GetAnimation(ClipLease.Get());
    REQUIRE(Clip != nullptr);
    CHECK(Clip->DurationSec == Catch::Approx(1.0f));
    bool BendsSpine = false;
    bool OpensMorph = false;
    for (const asset::AnimationChannelBinaryDescription& Channel : Clip->Channels) {
        const usize LastKey = Channel.FirstValueIndex + usize{Channel.SampleCount - 1u} * Channel.ValueArity;
        if (Channel.TargetProperty == asset::AnimationTargetProperty::Rotation) {
            BendsSpine = true;
            CHECK(Clip->KeyframeValues[Channel.FirstValueIndex + 3u] == Catch::Approx(1.0f));
            CHECK(std::abs(Clip->KeyframeValues[LastKey + 3u]) == Catch::Approx(std::sqrt(0.5f)));
        } else if (Channel.TargetProperty == asset::AnimationTargetProperty::MorphWeights) {
            OpensMorph = true;
            CHECK(Clip->KeyframeValues[Channel.FirstValueIndex] == Catch::Approx(0.0f));
            CHECK(Clip->KeyframeValues[LastKey] == Catch::Approx(1.0f));
        }
    }
    CHECK(BendsSpine);
    CHECK(OpensMorph);
}

TEST_CASE("A file that is not FBX is refused with its name", "[cooker]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Temporary("plana_fbx_refusal_test");
    const std::filesystem::path Fbx = Temporary.Path / "broken.fbx";
    std::ofstream(Fbx) << "not an fbx";
    CHECK(
        test::FailureMessage(cooker::CookGltfFile(Fbx.string(), (Temporary.Path / "cooked").string()))
            .contains("broken.fbx' is not a readable FBX file")
    );
}
#endif
