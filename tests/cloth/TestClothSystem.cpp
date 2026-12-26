#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "TestSkirt.h"
#include "plana/anim/AnimationCacheRuntimeComponent.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/cloth/Cloth.h"
#include "plana/cloth/ClothRuntimeComponent.h"
#include "plana/core/JobSystem.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

struct ClothStage {
    core::JobSystem Jobs;
    world::World World;
    cloth::ClothSolvers Solvers;
    world::SystemScheduler Systems;
    asset::SkeletonAssetPtr Skeleton;
    asset::HumanoidAvatarPtr Avatar;
    u64 Tick = 0;

    ClothStage() {
        Jobs.Initialize(2);
        anim::AnimationEngine::RegisterComponents(World);
        cloth::RegisterClothTypes(World);
        World.SetService(Jobs);
        REQUIRE(Systems.AddSystem({
            .Name = "anim.finish",
            .Stage = world::SystemStage::Animation,
            .Run = [](world::SystemContext&) {},
        }));
        REQUIRE(cloth::AddClothSystems(Systems, World, Solvers));

        test::Skirt Skirt(6);
        auto Made = std::make_shared<asset::SkeletonAssetData>(Skirt.Skeleton);
        Made->Cloth = Skirt.Cook();
        Skeleton = std::move(Made);
        Avatar = std::make_shared<asset::HumanoidAvatarData>(Skirt.Avatar);
    }

    ~ClothStage() {
        Jobs.Shutdown();
    }

    ClothStage(const ClothStage&) = delete;
    ClothStage& operator=(const ClothStage&) = delete;

    [[nodiscard]] world::EntityId SpawnWearer() {
        const world::EntityId Entity = World.Spawn("Wearer");
        World.AddOrReplace<world::TransformComponent>(Entity);
        World.AddOrReplace<world::MeshComponent>(Entity);
        World.AddOrReplace<anim::SkinnedMeshComponent>(Entity);
        World.AddOrReplace<anim::SpringBoneComponent>(Entity);
        auto& Cache = World.GetOrAdd<anim::AnimationCacheRuntimeComponent>(anim::AnimationWrite, Entity);
        Cache.Skeleton = Skeleton;
        Cache.Avatar = Avatar;
        Pose(Entity, core::Mat4{1.0f});
        return Entity;
    }

    void Pose(world::EntityId Entity, const core::Mat4& Moved) {
        auto& Run = World.GetOrAdd<anim::SkinnedMeshRuntimeComponent>(anim::AnimationWrite, Entity);
        asset::ComputeSkeletonBindModelMatrices(*Skeleton, Run.ModelSpaceMatrices);
        for (core::Mat4& Joint : Run.ModelSpaceMatrices) {
            Joint = Moved * Joint;
        }
        Run.SkinningMatrices.Edit().assign(Skeleton->Joints.size(), Moved);
    }

    void Run(f32 DeltaSec, u32 Ticks = 1) {
        for (u32 Count = 0; Count < Ticks; ++Count) {
            World.SetResource(world::FixedTime{.Tick = ++Tick, .DeltaSec = DeltaSec, .Deterministic = true});
            world::SystemContext Context{.TargetWorld = &World, .Stage = world::SystemStage::Animation};
            REQUIRE(Systems.RunStage(world::SystemStage::Animation, Context));
        }
    }

    [[nodiscard]] std::span<const core::Mat4> ClothMatrices(world::EntityId Entity) const {
        return std::span(cloth::FindShownPalette(World, Entity)->Get()).subspan(Skeleton->Joints.size());
    }

    [[nodiscard]] bool FollowsBones(world::EntityId Entity) const {
        const std::span<const core::Mat4> Cloth = ClothMatrices(Entity);
        const core::Mat4 Bones = anim::FindSkinningPalette(World, Entity).front();
        return Cloth.size() == Skeleton->Cloth.Vertices.size() &&
            std::ranges::all_of(Cloth, [&](const core::Mat4& Vertex) {
                   return Vertex == Bones;
               });
    }
};

constexpr f32 TickSec = 1.0f / 60.0f;

}  // namespace

TEST_CASE("A visible character's cloth moves on its own, a hidden or tiny one's follows the bones", "[cloth]") {
    ClothStage Stage;
    const world::EntityId Shown = Stage.SpawnWearer();
    const world::EntityId Hidden = Stage.SpawnWearer();
    const world::EntityId Tiny = Stage.SpawnWearer();
    Stage.World.GetOrAdd<anim::SkinnedMeshRuntimeComponent>(anim::AnimationWrite, Tiny).LooksSmall = true;
    Stage.World.AddOrReplace<world::VisibilityComponent>(
        Hidden,
        world::VisibilityComponent{.Value = world::Visibility::Hidden}
    );
    Stage.World.SyncTransforms();
    Stage.Run(TickSec, 5);
    CHECK_FALSE(Stage.FollowsBones(Shown));
    CHECK(Stage.FollowsBones(Hidden));
    CHECK(Stage.FollowsBones(Tiny));

    Stage.World.Get<anim::SpringBoneComponent>(Shown).Enabled = false;
    Stage.Run(TickSec);
    CHECK(Stage.FollowsBones(Shown));
}

TEST_CASE("Paused cloth stands still and follows a pose that is changed by hand", "[cloth]") {
    ClothStage Stage;
    const world::EntityId Wearer = Stage.SpawnWearer();
    Stage.Run(TickSec, 5);
    const std::span<const core::Mat4> Now = Stage.ClothMatrices(Wearer);
    const std::vector<core::Mat4> Before(Now.begin(), Now.end());
    Stage.Run(0.0f, 2);
    CHECK(std::ranges::equal(Stage.ClothMatrices(Wearer), Before));

    Stage.Pose(Wearer, glm::translate(core::Mat4{1.0f}, core::Vec3{0.0f, 0.3f, 0.0f}));
    Stage.Run(0.0f);
    CHECK(Stage.FollowsBones(Wearer));
}

TEST_CASE("Cloth solvers go away with the last character that wears them", "[cloth]") {
    ClothStage Stage;
    const world::EntityId Wearer = Stage.SpawnWearer();
    Stage.Run(TickSec);
    CHECK(Stage.Solvers.OfSkeleton.size() == 1u);
    Stage.World.Despawn(Wearer);
    Stage.Skeleton.reset();
    Stage.Run(TickSec);
    CHECK(Stage.Solvers.OfSkeleton.empty());
}
