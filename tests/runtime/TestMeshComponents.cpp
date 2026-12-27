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

namespace {

using namespace plana;

[[nodiscard]] world::EntityId SpawnBox(world::World& World, const char* Name, world::EntityId Parent = {}) {
    const world::EntityId Entity = World.Spawn(Name);
    World.AddOrReplace<world::TransformComponent>(Entity);
    if (Parent.IsValid()) {
        World.AddOrReplace<world::ChildOfComponent>(Entity, world::ChildOfComponent{.Parent = World.MakeRef(Parent)});
    }
    World.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath = core::MeshPath(asset::BuiltinBoxMeshPath);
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
