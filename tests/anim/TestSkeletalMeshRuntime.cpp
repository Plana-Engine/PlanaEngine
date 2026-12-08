#include <catch2/catch_test_macros.hpp>

#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/SkeletalMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE(
    "SkeletalMeshRuntime holds the shown pose; caches follow the world without a despawn hook",
    "[anim][skeletal_mesh_runtime]"
) {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const auto SpawnMesh = [&](const char* Name) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<anim::SkeletalMeshComponent>(Entity).SkeletonAssetPath =
            "engine://models/mpfb2_human/skeleton";
        return Entity;
    };
    const world::EntityId Master = SpawnMesh("Master");
    const world::EntityId Follower = SpawnMesh("Follower");
    World.TryGet<anim::SkeletalMeshComponent>(Follower)->MasterPose = World.MakeRef(Master);
    const world::EntityId Extra = SpawnMesh("Extra");

    Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);

    // The prepare stage adds the component; the master's holds its palette, the follower shows the master's.
    const auto* MasterRun = World.TryGet<anim::SkeletalMeshRuntimeComponent>(Master);
    const auto* FollowerRun = World.TryGet<anim::SkeletalMeshRuntimeComponent>(Follower);
    REQUIRE(MasterRun != nullptr);
    REQUIRE(FollowerRun != nullptr);
    CHECK_FALSE(MasterRun->UsesMasterPose);
    CHECK(FollowerRun->UsesMasterPose);
    CHECK(MasterRun->Avatar != nullptr);
    REQUIRE_FALSE(MasterRun->SkinningMatrices.empty());
    CHECK(anim::FindPoseOwner(World, Follower) == Master);
    CHECK(anim::FindSkinningPalette(World, Follower).data() == MasterRun->SkinningMatrices.data());
    CHECK(anim::FindEntityAvatar(World, Follower) == MasterRun->Avatar.get());
    CHECK(anim::FindModelSpaceMatrices(World, Follower).size() == MasterRun->SkinningMatrices.size());
    CHECK(Animation.Inspect()["tracked_entities"].AsU64().value_or(0ULL) == 3ULL);

    // Dropping the caches keeps what other modules read: it lives on the entity.
    Animation.ResetCaches();
    CHECK(anim::FindEntityAvatar(World, Master) != nullptr);
    CHECK_FALSE(anim::FindSkinningPalette(World, Master).empty());

    // A despawned entity and one that lost its SkeletalMesh leave the caches on the next prepare stage.
    Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
    CHECK(Animation.Inspect()["tracked_entities"].AsU64().value_or(0ULL) == 3ULL);
    REQUIRE(World.Despawn(Extra));
    REQUIRE(World.Remove<anim::SkeletalMeshComponent>(Follower));
    Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
    CHECK(Animation.Inspect()["tracked_entities"].AsU64().value_or(0ULL) == 1ULL);
    CHECK_FALSE(World.Has<anim::SkeletalMeshRuntimeComponent>(Follower));
    CHECK(anim::FindPoseOwner(World, Follower) == Follower);
    CHECK(anim::FindSkinningPalette(World, Follower).empty());

    Assets.Shutdown();
    Jobs.Shutdown();
}
