#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/LogHistory.h"
#include "plana/render/RenderScene.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

// What render extraction makes of Mesh, MaterialOverride, DebugWireBox and Visibility, and of a skinned model drawn
// by a Mesh without a SkinnedMesh.

namespace {

using namespace plana;

[[nodiscard]] world::EntityId SpawnBox(world::World& World, const char* Name, world::EntityId Parent = {}) {
    const world::EntityId Entity = World.Spawn(Name);
    World.AddOrReplace<world::TransformComponent>(Entity);
    if (Parent.IsValid()) {
        World.AddOrReplace<world::ChildOfComponent>(Entity).Parent = World.MakeRef(Parent);
    }
    World.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath = std::string(asset::BuiltinBoxMeshPath);
    return Entity;
}

[[nodiscard]] usize CountObjects(const render::RenderScene& Scene, world::EntityId Entity) {
    return static_cast<usize>(std::ranges::count_if(Scene.Objects, [&](const render::RenderObject& Object) {
        return Object.EntityId == Entity.Pack64();
    }));
}

[[nodiscard]] const render::RenderObject* FindObject(const render::RenderScene& Scene, world::EntityId Entity) {
    const auto Found = std::ranges::find_if(Scene.Objects, [&](const render::RenderObject& Object) {
        return Object.EntityId == Entity.Pack64();
    });
    return Found != Scene.Objects.end() ? &*Found : nullptr;
}

}  // namespace

TEST_CASE("Mesh draws with its MaterialOverride and DebugWireBox; Hidden parents hide it", "[runtime][mesh]") {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-mesh-components")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera).Position = core::WorldPosition64{0.0, 1.0, 6.0};
    World.AddOrReplace<world::CameraComponent>(Camera);

    const world::EntityId Plain = SpawnBox(World, "Plain");
    World.TryGet<world::MeshComponent>(Plain)->CastShadows = false;
    const world::EntityId Tinted = SpawnBox(World, "Tinted");
    auto& Material = World.AddOrReplace<world::MaterialOverrideComponent>(Tinted);
    Material.TintColor = core::Vec4{0.2f, 0.4f, 0.6f, 1.0f};
    Material.UvScale = core::Vec2{4.0f, 2.0f};
    Material.ShadingModel = world::ShadingModelOverride::Unlit;
    const world::EntityId Wired = SpawnBox(World, "Wired");
    World.AddOrReplace<world::DebugWireBoxComponent>(Wired);
    const world::EntityId Parent = SpawnBox(World, "HiddenParent");
    World.AddOrReplace<world::VisibilityComponent>(Parent).Value = world::Visibility::Hidden;
    const world::EntityId Child = SpawnBox(World, "InheritingChild", Parent);
    const world::EntityId Shown = SpawnBox(World, "VisibleChild", Parent);
    World.AddOrReplace<world::VisibilityComponent>(Shown).Value = world::Visibility::Visible;

    const render::RenderScene Scene = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    const render::RenderObject* PlainObject = FindObject(Scene, Plain);
    REQUIRE(PlainObject != nullptr);
    CHECK_FALSE(PlainObject->CastShadows);
    CHECK(PlainObject->TintColor == core::Vec4{1.0f, 1.0f, 1.0f, 1.0f});
    CHECK(PlainObject->ShadingOverride == render::RenderShadingModelOverride::FromMaterial);
    const render::RenderObject* TintedObject = FindObject(Scene, Tinted);
    REQUIRE(TintedObject != nullptr);
    CHECK(TintedObject->CastShadows);
    CHECK(TintedObject->TintColor == core::Vec4{0.2f, 0.4f, 0.6f, 1.0f});
    CHECK(TintedObject->UvScale == core::Vec2{4.0f, 2.0f});
    CHECK(TintedObject->ShadingOverride == render::RenderShadingModelOverride::Unlit);
    CHECK(CountObjects(Scene, Wired) == 1u);
    CHECK(Scene.DebugLines.size() >= 12u);  // the edges of the wire box
    CHECK(CountObjects(Scene, Parent) == 0u);
    CHECK(CountObjects(Scene, Child) == 0u);
    CHECK(CountObjects(Scene, Shown) == 1u);
}

TEST_CASE("A skinned model on a Mesh without a SkinnedMesh is not drawn and names the fix once", "[runtime][mesh]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-mesh-unskinned")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Heroine = World.Spawn("RigidHeroine");
    World.AddOrReplace<world::TransformComponent>(Heroine);
    World.AddOrReplace<world::MeshComponent>(Heroine).MeshAssetPath = "engine://models/vroid_sample_a";
    const world::EntityId Box = SpawnBox(World, "Box");

    const u64 LogStart = Engine.GetLogHistory().GetLastSequence();
    const render::RenderScene First = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    const render::RenderScene Second = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    CHECK(CountObjects(First, Heroine) == 0u);
    CHECK(CountObjects(Second, Heroine) == 0u);
    CHECK(CountObjects(Second, Box) == 1u);
    const core::LogHistoryReadResult Logs = Engine.GetLogHistory().Read(LogStart, core::LogLevel::Error, 64);
    const auto Reports = static_cast<usize>(std::ranges::count_if(Logs.Entries, [](const core::LogHistoryEntry& Entry) {
        return Entry.Message.find("add a SkinnedMesh") != std::string::npos &&
            Entry.Message.find("RigidHeroine") != std::string::npos;
    }));
    CHECK(Reports == 1u);

    // With its SkinnedMesh the same model is drawn, skinned once the animation has posed it.
    auto& Skinned = World.AddOrReplace<anim::SkinnedMeshComponent>(Heroine);
    Skinned.SkeletonAssetPath = "engine://models/vroid_sample_a/skeleton";
    Skinned.AvatarAssetPath = "engine://models/vroid_sample_a/avatar";
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const render::RenderScene Posed = Engine.BuildWorldRenderScene({.WaitForAssets = true});
    REQUIRE(CountObjects(Posed, Heroine) > 0u);
    CHECK(FindObject(Posed, Heroine)->HasSkinning);
}
