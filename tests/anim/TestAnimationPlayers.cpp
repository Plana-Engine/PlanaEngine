#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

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

namespace {

[[nodiscard]] core::Json ComponentsFromText(std::string_view Text) {
    std::optional<core::Json> Parsed = core::Json::Parse(Text);
    REQUIRE(Parsed.has_value());
    return *std::move(Parsed);
}

}  // namespace

TEST_CASE("An Animator plays through one player; an entity holding both players is refused", "[anim][players]") {
    world::World World;
    anim::AnimationEngine::RegisterComponents(World);

    const core::Json BothPlayers = ComponentsFromText(
        R"({"Transform": {}, "Mesh": {}, "SkinnedMesh": {}, "Animator": {}, )"
        R"("AnimationClipPlayer": {}, "AnimationGraphPlayer": {}})"
    );
    const std::string Conflict = World.FindComponentRuleErrors(world::EntityId{}, BothPlayers);
    CHECK(Conflict.find("AnimationClipPlayer conflicts with AnimationGraphPlayer") != std::string::npos);

    const core::Json ClipOnly =
        ComponentsFromText(R"({"Transform": {}, "Mesh": {}, "SkinnedMesh": {}, "AnimationClipPlayer": {}})");
    CHECK(
        World.FindComponentRuleErrors(world::EntityId{}, ClipOnly).find("AnimationClipPlayer needs Animator") !=
        std::string::npos
    );
    const core::Json GraphCharacter = ComponentsFromText(
        R"({"Transform": {}, "Mesh": {}, "SkinnedMesh": {}, "Animator": {}, "AnimationGraphPlayer": {}})"
    );
    CHECK(World.FindComponentRuleErrors(world::EntityId{}, GraphCharacter).empty());

    // Swapping one player for the other in one edit is allowed; adding the second is not.
    const world::EntityId Character = World.Spawn("Character");
    World.AddOrReplace<world::TransformComponent>(Character);
    World.AddOrReplace<world::MeshComponent>(Character);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Character);
    World.AddOrReplace<anim::AnimatorComponent>(Character);
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Character);
    const core::Json AddClip = ComponentsFromText(R"({"AnimationClipPlayer": {}})");
    CHECK_FALSE(World.FindComponentRuleErrors(Character, AddClip).empty());
    const std::vector<std::string> RemoveGraph{"AnimationGraphPlayer"};
    CHECK(World.FindComponentRuleErrors(Character, AddClip, RemoveGraph).empty());

    // C++ code that puts both on directly is caught by the per-tick recheck.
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
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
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
            "engine://models/mpfb2_human/skeleton";
        World.AddOrReplace<anim::AnimatorComponent>(Entity);
        return Entity;
    };
    const world::EntityId Still = SpawnCharacter("Still");
    const world::EntityId Seated = SpawnCharacter("Seated");
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Seated).ClipAssetPath =
        "engine://models/mpfb2_human/anim_SitDriving";

    for (i32 Tick = 0; Tick < 5; ++Tick) {
        Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
    }
    const std::span<const core::Mat4> StillPose = anim::FindModelSpaceMatrices(World, Still);
    const std::span<const core::Mat4> SeatedPose = anim::FindModelSpaceMatrices(World, Seated);
    REQUIRE_FALSE(StillPose.empty());
    REQUIRE(StillPose.size() == SeatedPose.size());
    const auto* Shown = World.TryGet<anim::SkinnedMeshRuntimeComponent>(Still);
    REQUIRE(Shown != nullptr);
    CHECK(Shown->LocalPoses.size() == StillPose.size());

    // The bind pose: every joint's model matrix is its inverse bind matrix inverted, so the skinning palette is
    // identity.
    for (const core::Mat4& Skin : Shown->SkinningMatrices) {
        for (i32 Column = 0; Column < 4; ++Column) {
            for (i32 Row = 0; Row < 4; ++Row) {
                CHECK(std::abs(Skin[Column][Row] - (Column == Row ? 1.0f : 0.0f)) < 1e-4f);
            }
        }
    }
    f32 Difference = 0.0f;
    for (usize Joint = 0; Joint < StillPose.size(); ++Joint) {
        Difference += glm::length(core::Vec3{StillPose[Joint][3]} - core::Vec3{SeatedPose[Joint][3]});
    }
    CHECK(Difference > 0.1f);
}

TEST_CASE("SpringBoneRuntime follows the SpringBone component and is never saved", "[anim][springbone][players]") {
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    world::World World;
    anim::AnimationEngine Animation;
    anim::AnimationEngine::RegisterComponents(World);
    const world::EntityId Heroine = World.Spawn("Heroine");
    World.AddOrReplace<world::TransformComponent>(Heroine);
    World.AddOrReplace<world::MeshComponent>(Heroine).MeshAssetPath = "engine://models/vroid_sample_a";
    auto& Mesh = World.AddOrReplace<anim::SkinnedMeshComponent>(Heroine);
    Mesh.SkeletonAssetPath = "engine://models/vroid_sample_a/skeleton";
    Mesh.AvatarAssetPath = "engine://models/vroid_sample_a/avatar";
    World.AddOrReplace<anim::SpringBoneComponent>(Heroine);

    Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
    Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
    const auto* SpringRun = World.TryGet<anim::SpringBoneRuntimeComponent>(Heroine);
    REQUIRE(SpringRun != nullptr);
    CHECK(SpringRun->Simulation.SimInitialized);
    CHECK_FALSE(SpringRun->Simulation.CurrentTails.empty());
    CHECK(World.SerializeEntity(Heroine, core::FieldFlags::Inspectable)["components"].Contains("SpringBoneRuntime"));
    CHECK_FALSE(
        World.SerializeEntity(Heroine, core::FieldFlags::Serializable)["components"].Contains("SpringBoneRuntime")
    );

    // Dropping the caches keeps the swing (it is on the entity); removing the SpringBone removes it.
    const u32 ResetsBefore = SpringRun->Simulation.ResetCount;
    Animation.ResetCaches();
    Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
    REQUIRE(World.TryGet<anim::SpringBoneRuntimeComponent>(Heroine) != nullptr);
    CHECK(World.TryGet<anim::SpringBoneRuntimeComponent>(Heroine)->Simulation.ResetCount == ResetsBefore);
    REQUIRE(World.Remove<anim::SpringBoneComponent>(Heroine));
    Animation.Step(World, Assets, Jobs, 1.0f / 60.0f, true);
    CHECK(World.TryGet<anim::SpringBoneRuntimeComponent>(Heroine) == nullptr);
}
