#include <catch2/catch_test_macros.hpp>

#include "AnimationWriteKey.h"
#include "TestAnimationTick.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE(
    "SkinnedMeshRuntime holds the shown pose; caches follow the world without a despawn hook",
    "[anim][skinned_mesh_runtime]"
) {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const auto SpawnMesh = [&](const char* Name) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        World.AddOrReplace<anim::SkinnedMeshComponent>(Entity).SkeletonAssetPath =
            core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
        return Entity;
    };
    const world::EntityId Leader = SpawnMesh("Leader");
    const world::EntityId Follower = SpawnMesh("Follower");
    World.AddOrReplace<anim::LeaderPoseComponent>(Follower).Leader = World.MakeRef(Leader);
    const world::EntityId Extra = SpawnMesh("Extra");

    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);

    const auto* LeaderRun = World.TryGet<anim::SkinnedMeshRuntimeComponent>(Leader);
    const auto* FollowerRun = World.TryGet<anim::SkinnedMeshRuntimeComponent>(Follower);
    REQUIRE(LeaderRun != nullptr);
    REQUIRE(FollowerRun != nullptr);
    CHECK_FALSE(LeaderRun->ShowsLeaderPose);
    CHECK(FollowerRun->ShowsLeaderPose);
    CHECK(LeaderRun->Avatar != nullptr);
    REQUIRE_FALSE(LeaderRun->SkinningMatrices.Get().empty());
    CHECK(anim::FindPoseOwner(World, Follower) == Leader);
    CHECK(anim::FindSkinningPalette(World, Follower).data() == LeaderRun->SkinningMatrices.Get().data());
    CHECK(anim::FindEntityAvatar(World, Follower) == LeaderRun->Avatar.get());
    CHECK(anim::FindModelSpaceMatrices(World, Follower).size() == LeaderRun->SkinningMatrices.Get().size());
    CHECK(Animation.Inspect(World)["tracked_entities"] == 3ULL);

    World.AddOrReplace<anim::LeaderPoseComponent>(Extra).Leader = World.MakeRef(Follower);
    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(anim::FindPoseOwner(World, Extra) == Leader);
    World.Remove<anim::LeaderPoseComponent>(Extra);

    Animation.DropSharedCaches();
    anim::AnimationEngine::ForgetEntityCaches(anim::AnimationCacheWorld(World, anim::AnimationWrite));
    CHECK(anim::FindEntityAvatar(World, Leader) != nullptr);
    CHECK_FALSE(anim::FindSkinningPalette(World, Leader).empty());

    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(Animation.Inspect(World)["tracked_entities"] == 3ULL);
    REQUIRE(World.IsAlive(Extra));
    World.Despawn(Extra);
    World.Remove<anim::LeaderPoseComponent>(Follower);
    World.Remove<anim::SkinnedMeshComponent>(Follower);
    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(Animation.Inspect(World)["tracked_entities"] == 1ULL);
    CHECK_FALSE(World.Has<anim::SkinnedMeshRuntimeComponent>(Follower));
    CHECK(anim::FindPoseOwner(World, Follower) == Follower);
    CHECK(anim::FindSkinningPalette(World, Follower).empty());

    Assets.Shutdown();
    Jobs.Shutdown();
}
