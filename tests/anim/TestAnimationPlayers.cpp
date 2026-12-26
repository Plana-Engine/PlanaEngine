#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <span>
#include <string>
#include <vector>

#include "AnimationEvaluation.h"
#include "AnimationWriteKey.h"
#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestJsonText.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/anim/SpringBoneRuntimeComponent.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;

TEST_CASE("An Animator plays through one player; an entity holding both players is refused", "[anim][players]") {
    world::World World;
    anim::AnimationEngine::RegisterComponents(World);

    const core::Json BothPlayers = test::ParseJsonText(
        R"({"Transform": {}, "Mesh": {}, "SkinnedMesh": {}, "Animator": {}, )"
        R"("AnimationClipPlayer": {}, "AnimationGraphPlayer": {}})"
    );
    const std::string Conflict = World.FindComponentRuleErrors(world::EntityId{}, BothPlayers);
    CHECK(Conflict.find("AnimationClipPlayer conflicts with AnimationGraphPlayer") != std::string::npos);

    const core::Json ClipOnly =
        test::ParseJsonText(R"({"Transform": {}, "Mesh": {}, "SkinnedMesh": {}, "AnimationClipPlayer": {}})");
    CHECK(
        World.FindComponentRuleErrors(world::EntityId{}, ClipOnly).find("AnimationClipPlayer needs Animator") !=
        std::string::npos
    );
    const core::Json GraphCharacter = test::ParseJsonText(
        R"({"Transform": {}, "Mesh": {}, "SkinnedMesh": {}, "Animator": {}, "AnimationGraphPlayer": {}})"
    );
    CHECK(World.FindComponentRuleErrors(world::EntityId{}, GraphCharacter).empty());

    const world::EntityId Character = World.Spawn("Character");
    World.AddOrReplace<world::TransformComponent>(Character);
    World.AddOrReplace<world::MeshComponent>(Character);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Character);
    World.AddOrReplace<anim::AnimatorComponent>(Character);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Character);
    const core::Json AddClip = test::ParseJsonText(R"({"AnimationClipPlayer": {}})");
    CHECK_FALSE(World.FindComponentRuleErrors(Character, AddClip).empty());
    const std::vector<std::string> RemoveGraph{"AnimationGraphPlayer"};
    CHECK(World.FindComponentRuleErrors(Character, AddClip, RemoveGraph).empty());

    CHECK(World.RecheckComponentRules().empty());
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Character);
    CHECK(
        World.RecheckComponentRules().find("AnimationClipPlayer conflicts with AnimationGraphPlayer") !=
        std::string::npos
    );
}

TEST_CASE("A clip player poses the skeleton; an Animator without a player holds the bind pose", "[anim][players]") {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const auto SpawnCharacter = [&](const char* Name) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        World.AddOrReplace<anim::SkinnedMeshComponent>(Entity).SkeletonAssetPath =
            core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        return Entity;
    };
    const world::EntityId Still = SpawnCharacter("Still");
    const world::EntityId Running = SpawnCharacter("Running");
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Running).ClipAssetPath =
        core::AnimationClipPath("engine://models/mpfb2_human/mpfb2_human.glb/anim_RunFwd");

    for (i32 Tick = 0; Tick < 5; ++Tick) {
        test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    }
    const std::span<const core::Mat4> StillPose = anim::FindModelSpaceMatrices(World, Still);
    const std::span<const core::Mat4> RunningPose = anim::FindModelSpaceMatrices(World, Running);
    REQUIRE_FALSE(StillPose.empty());
    REQUIRE(StillPose.size() == RunningPose.size());
    const auto* Shown = World.TryGet<anim::SkinnedMeshRuntimeComponent>(Still);
    REQUIRE(Shown != nullptr);
    CHECK(Shown->LocalPoses.size() == StillPose.size());

    for (const core::Mat4& Skin : Shown->SkinningMatrices.Get()) {
        for (i32 Column = 0; Column < 4; ++Column) {
            for (i32 Row = 0; Row < 4; ++Row) {
                CHECK(std::abs(Skin[Column][Row] - (Column == Row ? 1.0f : 0.0f)) < 1e-4f);
            }
        }
    }
    f32 Difference = 0.0f;
    for (usize Joint = 0; Joint < StillPose.size(); ++Joint) {
        Difference += glm::length(core::Vec3{StillPose[Joint][3]} - core::Vec3{RunningPose[Joint][3]});
    }
    CHECK(Difference > 0.1f);
}

TEST_CASE("A long-running loop time wraps by whole clips, so it keeps its place in the clip", "[anim][players]") {
    CHECK(anim::KeepLoopTimePrecise(100.0f, 1.5f) == 100.0f);
    CHECK(anim::KeepLoopTimePrecise(3601.0f, 1.5f) == 1.0f);
    CHECK(anim::KeepLoopTimePrecise(-3601.0f, 1.5f) == -1.0f);
}

TEST_CASE("A character that has been standing for days still moves at its normal speed", "[anim][players]") {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));
    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
    const world::EntityId Guard = World.Spawn("Guard");
    World.AddOrReplace<world::TransformComponent>(Guard);
    World.AddOrReplace<world::MeshComponent>(Guard);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Guard).SkeletonAssetPath =
        core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
    World.AddOrReplace<anim::AnimatorComponent>(Guard).StartTimeSec = 600'000.0f;
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Guard).Graph =
        core::AnimationGraphPath(test::BlendSpaceGraph);

    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    const f32 StartSec = World.Get<anim::AnimatorRuntimeComponent>(Guard).CurrentTimeSec;
    for (i32 Tick = 0; Tick < 60; ++Tick) {
        test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    }
    const f32 ElapsedSec = World.Get<anim::AnimatorRuntimeComponent>(Guard).CurrentTimeSec - StartSec;
    CHECK(std::abs(ElapsedSec - 1.0f) < 0.01f);
}

TEST_CASE("SpringBoneRuntime follows the SpringBone component and is never saved", "[anim][springbone][players]") {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Heroine = World.Spawn("Heroine");
    World.AddOrReplace<world::TransformComponent>(Heroine);
    World.AddOrReplace<world::MeshComponent>(Heroine).MeshAssetPath =
        core::MeshPath("engine://models/vroid_sample_a/vroid_sample_a.vrm");
    auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Heroine);
    Mesh.SkeletonAssetPath = core::SkeletonPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/skeleton");
    Mesh.AvatarAssetPath = core::AvatarPath("engine://models/vroid_sample_a/vroid_sample_a.vrm/avatar");
    World.AddOrReplace<anim::SpringBoneComponent>(Heroine);

    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    const auto* SpringRun = World.TryGet<anim::SpringBoneRuntimeComponent>(Heroine);
    REQUIRE(SpringRun != nullptr);
    CHECK(SpringRun->Simulation.SimInitialized);
    CHECK_FALSE(SpringRun->Simulation.CurrentTails.empty());
    CHECK(World.SerializeEntity(Heroine, core::FieldFilter::All)["components"].Contains("SpringBoneRuntime"));
    CHECK_FALSE(World.SerializeEntity(Heroine, core::FieldFilter::Saved)["components"].Contains("SpringBoneRuntime"));

    const u32 ResetsBefore = SpringRun->Simulation.ResetCount;
    Animation.DropSharedCaches();
    anim::AnimationEngine::ForgetEntityCaches(anim::AnimationCacheWorld(World, anim::AnimationWrite));
    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    REQUIRE(World.TryGet<anim::SpringBoneRuntimeComponent>(Heroine) != nullptr);
    CHECK(World.Get<anim::SpringBoneRuntimeComponent>(Heroine).Simulation.ResetCount == ResetsBefore);
    World.Remove<anim::SpringBoneComponent>(Heroine);
    test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
    CHECK(World.TryGet<anim::SpringBoneRuntimeComponent>(Heroine) == nullptr);
}

TEST_CASE("A character driven by a timeline shows its clip alone, whatever it did before", "[anim][players]") {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    world::World World;
    anim::AnimationEngine Animation;
    Animation.GetAnimationGraphs().SetFileSystem(&Vfs);
    anim::AnimationEngine::RegisterComponents(World);
    const auto SpawnCharacter = [&](const char* Name) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        World.AddOrReplace<anim::SkinnedMeshComponent>(Entity).SkeletonAssetPath =
            core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Entity).Graph =
            core::AnimationGraphPath(test::BlendSpaceGraph);
        return Entity;
    };
    const world::EntityId Rolling = SpawnCharacter("Rolling");
    const world::EntityId Standing = SpawnCharacter("Standing");
    const auto StepTicks = [&](i32 Count) {
        for (i32 Tick = 0; Tick < Count; ++Tick) {
            test::RunAnimationTick(Animation, World, Assets, Jobs, 1.0f / 60.0f);
        }
    };
    StepTicks(10);
    World.SendRequest(anim::AnimationActionRequest{.Target = World.MakeRef(Rolling), .StateName = "Rolling"_id});
    StepTicks(3);

    for (i32 Tick = 0; Tick < 5; ++Tick) {
        for (const world::EntityId Driven : {Rolling, Standing}) {
            World.SendRequest(
                anim::AnimationExternalDriveRequest{
                    .Target = World.MakeRef(Driven),
                    .ClipPath =
                        core::AnimationClipPath("engine://models/mpfb2_human/mpfb2_human.glb/anim_WaveUpperBody"),
                    .TimeSec = 0.5f,
                }
            );
        }
        StepTicks(1);
        const std::span<const core::Mat4> Shown = anim::FindModelSpaceMatrices(World, Rolling);
        const std::span<const core::Mat4> Expected = anim::FindModelSpaceMatrices(World, Standing);
        REQUIRE(Shown.size() == Expected.size());
        REQUIRE_FALSE(Shown.empty());
        f32 WorstM = 0.0f;
        for (usize Joint = 0; Joint < Shown.size(); ++Joint) {
            WorstM = std::max(WorstM, glm::length(Shown[Joint][3] - Expected[Joint][3]));
        }
        INFO("tick " << Tick);
        CHECK(WorstM < 1e-3f);
    }
    Assets.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("While a person edits a paused scene, a new start time and clip show at once", "[anim][players]") {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR});
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const auto SpawnRunning = [&World](const char* Name, f32 StartTimeSec, const core::AnimationClipPath& Clip) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        World.AddOrReplace<anim::SkinnedMeshComponent>(Entity).SkeletonAssetPath =
            core::SkeletonPath("engine://models/mpfb2_human/mpfb2_human.glb/skeleton");
        World.AddOrReplace<anim::AnimatorComponent>(Entity).StartTimeSec = StartTimeSec;
        World.AddOrReplace<anim::AnimationClipPlayerComponent>(Entity).ClipAssetPath = Clip;
        return Entity;
    };
    const core::AnimationClipPath Run("engine://models/mpfb2_human/mpfb2_human.glb/anim_RunFwd");
    const core::AnimationClipPath Walk("engine://models/mpfb2_human/mpfb2_human.glb/anim_WalkFwd");
    const world::EntityId Edited = SpawnRunning("Edited", 0.0f, Run);
    const world::EntityId Later = SpawnRunning("Later", 0.3f, Run);
    const world::EntityId Walking = SpawnRunning("Walking", 0.3f, Walk);
    const auto Hold = [&] {
        for (i32 Tick = 0; Tick < 3; ++Tick) {
            test::RunAnimationTick(Animation, World, Assets, Jobs, 0.0f);
        }
    };
    const auto Distance = [&World](world::EntityId A, world::EntityId B) {
        const std::span<const core::Mat4> First = anim::FindModelSpaceMatrices(World, A);
        const std::span<const core::Mat4> Second = anim::FindModelSpaceMatrices(World, B);
        REQUIRE_FALSE(First.empty());
        REQUIRE(First.size() == Second.size());
        f32 Sum = 0.0f;
        for (usize Joint = 0; Joint < First.size(); ++Joint) {
            Sum += glm::length(core::Vec3{First[Joint][3]} - core::Vec3{Second[Joint][3]});
        }
        return Sum;
    };

    Hold();
    CHECK(Distance(Edited, Later) > 0.1f);
    World.AddOrReplace<anim::AnimatorComponent>(Edited).StartTimeSec = 0.3f;
    Hold();
    CHECK(Distance(Edited, Later) < 1e-3f);
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Edited).ClipAssetPath = Walk;
    Hold();
    CHECK(Distance(Edited, Walking) < 1e-3f);
}
