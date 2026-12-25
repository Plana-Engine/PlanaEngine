#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestSystem.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/games/AllGameModules.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

TEST_CASE("An entity's component pools follow live membership in name order", "[world][ecs]") {
    using namespace plana;
    world::World Target;
    const world::EntityId Entity = Target.Spawn("subject");
    Target.AddOrReplace<world::TransformComponent>(Entity);
    Target.AddOrReplace<world::TagComponent>(Entity).Tag = "mark";
    Target.AddOrReplace<world::CameraComponent>(Target.Spawn("other"));

    const auto Pools = Target.GetEntityComponentPools(Entity);
    CHECK(std::ranges::is_sorted(Pools, {}, [](const world::IComponentPool* Pool) -> std::string_view {
        return Pool->GetTypeDescriptor().Name;
    }));
    CHECK(std::ranges::contains(Pools, Target.FindPool<world::NameComponent>()));
    CHECK(std::ranges::contains(Pools, Target.FindPool<world::TagComponent>()));
    CHECK(std::ranges::contains(Pools, Target.FindPool<world::TransformComponent>()));
    CHECK(std::ranges::contains(Pools, Target.FindPool<world::GlobalTransformComponent>()));
    CHECK_FALSE(std::ranges::contains(Pools, Target.FindPool<world::CameraComponent>()));

    Target.Remove<world::TagComponent>(Entity);
    CHECK_FALSE(std::ranges::contains(Target.GetEntityComponentPools(Entity), Target.FindPool<world::TagComponent>()));
    REQUIRE(Target.IsAlive(Entity));
    Target.Despawn(Entity);
    const world::EntityId Replacement = Target.Spawn("replacement");
    REQUIRE(Replacement.Index == Entity.Index);
    CHECK(Target.GetEntityComponentPools(Entity).empty());
    CHECK_FALSE(
        std::ranges::contains(Target.GetEntityComponentPools(Replacement), Target.FindPool<world::TransformComponent>())
    );
}

TEST_CASE("Instance-owned World ECS lifecycle, generational safety, and deterministic views", "[world][ecs]") {
    plana::world::World WorldA(0x1111ULL);
    plana::world::World WorldB(0x2222ULL);

    std::vector<plana::world::EntityId> Handles;
    Handles.reserve(2000);
    for (plana::u32 Index = 0; Index < 2000; ++Index) {
        const auto Entity = WorldA.Spawn("Entity_" + std::to_string(Index));
        plana::world::TransformComponent Transform{};
        Transform.Position = plana::core::WorldPosition64{static_cast<double>(Index), 1.0, -2.0};
        WorldA.AddOrReplace<plana::world::TransformComponent>(Entity, Transform);
        if ((Index % 2u) == 0u) {
            WorldA.AddOrReplace<plana::world::TagComponent>(Entity).Tag = "Even";
        }
        Handles.push_back(Entity);
    }

    REQUIRE(WorldA.GetAliveEntityCount() == 2000);
    REQUIRE(WorldB.GetAliveEntityCount() == 0);

    for (plana::usize Index = 1; Index < Handles.size(); Index += 2) {
        REQUIRE(WorldA.IsAlive(Handles[Index]));
        WorldA.Despawn(Handles[Index]);
        REQUIRE_FALSE(WorldA.IsAlive(Handles[Index]));
        REQUIRE(WorldA.TryGet<plana::world::TransformComponent>(Handles[Index]) == nullptr);
    }
    REQUIRE(WorldA.GetAliveEntityCount() == 1000);

    const auto Recycled = WorldA.Spawn("RecycledSlot");
    REQUIRE(Recycled.Index == Handles[1].Index);
    REQUIRE(Recycled.Generation > Handles[1].Generation);
    REQUIRE_FALSE(WorldA.IsAlive(Handles[1]));
    REQUIRE(WorldA.IsAlive(Recycled));

    const auto* Kept0 = WorldA.TryGet<plana::world::TagComponent>(Handles[0]);
    REQUIRE(Kept0 != nullptr);
    CHECK(Kept0->Tag == "Even");
    CHECK(WorldA.Get<plana::world::TransformComponent>(Handles[0]).Position.X == Catch::Approx(0.0));
}

TEST_CASE(
    "Each preserves entity order and callback arguments when the smallest pool is in the middle",
    "[world][ecs]"
) {
    using namespace plana;
    world::World Target;
    const auto First = Target.Spawn("first");
    const auto Second = Target.Spawn("second");
    const auto NoName = Target.Spawn();
    const auto NoCamera = Target.Spawn("no camera");
    for (const auto Entity : {Second, NoName, NoCamera, First}) {
        Target.AddOrReplace<world::TagComponent>(Entity);
    }
    for (const auto Entity : {First, Second, NoName, Target.Spawn("extra"), Target.Spawn("another")}) {
        Target.AddOrReplace<world::CameraComponent>(Entity);
    }

    std::vector<world::EntityId> Seen;
    Target.Each<world::NameComponent, world::TagComponent, world::CameraComponent>([&](world::EntityId Entity,
                                                                                       const world::NameComponent& Name,
                                                                                       world::TagComponent& Tag,
                                                                                       const world::CameraComponent&) {
        Tag.Tag = Name.Name;
        Seen.push_back(Entity);
    });
    CHECK(Seen == std::vector<world::EntityId>{First, Second});
    CHECK(Target.Get<world::TagComponent>(NoCamera).Tag.empty());

    Seen.clear();
    std::as_const(Target).Each<world::CameraComponent, world::NameComponent, world::TagComponent>(
        [&](world::EntityId Entity,
            const world::CameraComponent&,
            const world::NameComponent& Name,
            const world::TagComponent& Tag) {
            CHECK(Tag.Tag == Name.Name);
            Seen.push_back(Entity);
        }
    );
    CHECK(Seen == std::vector<world::EntityId>{First, Second});
}

TEST_CASE("Each on a const World visits the same entities and locks iteration", "[world][ecs]") {
    plana::world::World MutableWorld(0x3333ULL);
    std::vector<plana::world::EntityId> WithBoth;
    for (plana::u32 Index = 0; Index < 6; ++Index) {
        const auto Entity = MutableWorld.Spawn("Entity_" + std::to_string(Index));
        MutableWorld.AddOrReplace<plana::world::TransformComponent>(
            Entity,
            plana::world::TransformComponent{
                .Position = plana::core::WorldPosition64{static_cast<double>(Index), 0.0, 0.0}
            }
        );
        if ((Index % 3u) != 1u) {
            MutableWorld.AddOrReplace<plana::world::TagComponent>(Entity).Tag = std::to_string(Index);
            WithBoth.push_back(Entity);
        }
    }

    std::vector<plana::world::EntityId> MutableVisits;
    MutableWorld.Each<plana::world::TransformComponent, plana::world::TagComponent>(
        [&](plana::world::EntityId Entity,
            const plana::world::TransformComponent& /*Transform*/,
            plana::world::TagComponent& /*Tag*/) {
            MutableVisits.push_back(Entity);
        }
    );

    const plana::world::World& ReadOnlyWorld = MutableWorld;
    std::vector<plana::world::EntityId> ReadOnlyVisits;
    ReadOnlyWorld.Each<plana::world::TransformComponent, plana::world::TagComponent>(
        [&](plana::world::EntityId Entity,
            const plana::world::TransformComponent& Transform,
            const plana::world::TagComponent& Tag) {
            CHECK(ReadOnlyWorld.IsIterating());
            CHECK(std::to_string(static_cast<plana::i32>(Transform.Position.X)) == Tag.Tag);
            ReadOnlyVisits.push_back(Entity);
        }
    );

    CHECK_FALSE(ReadOnlyWorld.IsIterating());
    CHECK(ReadOnlyVisits == WithBoth);
    CHECK(ReadOnlyVisits == MutableVisits);

    REQUIRE(ReadOnlyWorld.FindPool<plana::physics::RagdollComponent>() == nullptr);
    plana::u32 VisitsWithoutPool = 0;
    ReadOnlyWorld.Each<plana::world::TransformComponent, plana::physics::RagdollComponent>(
        [&](plana::world::EntityId /*Entity*/,
            const plana::world::TransformComponent& /*Transform*/,
            const plana::physics::RagdollComponent& /*Ragdoll*/) {
            ++VisitsWithoutPool;
        }
    );
    CHECK(VisitsWithoutPool == 0u);
}

TEST_CASE("Find returns the first matching entity and Get the component that must be there", "[world][ecs]") {
    plana::world::World World(0x4444ULL);
    std::vector<plana::world::EntityId> Tagged;
    for (plana::u32 Index = 0; Index < 4; ++Index) {
        const auto Entity = World.Spawn("Entity_" + std::to_string(Index));
        World.AddOrReplace<plana::world::TagComponent>(Entity).Tag = (Index % 2u) == 0u ? "Even" : "Odd";
        Tagged.push_back(Entity);
    }

    REQUIRE(World.Find<plana::world::TagComponent>() == Tagged[0]);
    auto TaggedAs = [](std::string_view Wanted) {
        return [Wanted](plana::world::EntityId /*Entity*/, const plana::world::TagComponent& Tag) {
            return Tag.Tag == Wanted;
        };
    };
    const auto FirstOdd = World.Find<plana::world::TagComponent>(TaggedAs("Odd"));
    REQUIRE(FirstOdd == Tagged[1]);
    REQUIRE_FALSE(World.Find<plana::world::TagComponent>(TaggedAs("None")).IsValid());
    REQUIRE_FALSE(World.Find<plana::world::TransformComponent>().IsValid());

    World.Get<plana::world::TagComponent>(FirstOdd).Tag = "Changed";
    REQUIRE(std::as_const(World).Get<plana::world::TagComponent>(FirstOdd).Tag == "Changed");
}

TEST_CASE("Scene files hold only the fields that differ from a fresh component", "[world][scene]") {
    plana::world::World SourceWorld(0x5151ULL);
    const auto Crate = SourceWorld.Spawn("Crate");
    SourceWorld.AddOrReplace<plana::world::TransformComponent>(
        Crate,
        plana::world::TransformComponent{.Position = plana::core::WorldPosition64{1.0, 2.0, 3.0}}
    );
    SourceWorld.AddOrReplace<plana::world::MeshComponent>(Crate);
    SourceWorld.AddOrReplace<plana::world::MaterialOverrideComponent>(Crate).TintColor =
        plana::core::Vec4{0.5f, 0.5f, 0.5f, 1.0f};
    SourceWorld.AddOrReplace<plana::world::TagComponent>(Crate);

    const plana::core::Json Saved = plana::world::SceneSerializer::ToJson(SourceWorld);
    const plana::core::Json& Components = Saved["entities"][0]["components"];
    CHECK(Components["Transform"] == plana::core::Json{{"position", plana::core::Json{1.0, 2.0, 3.0}}});
    CHECK(Components["MaterialOverride"].Size() == 1u);
    CHECK(Components["MaterialOverride"].Contains("tint_color"));
    REQUIRE(Components.Contains("Tag"));
    CHECK(Components["Tag"].IsEmpty());
    REQUIRE(Components.Contains("Mesh"));
    CHECK(Components["Mesh"].IsEmpty());

    plana::world::World ReloadedWorld(0x5151ULL);
    REQUIRE(plana::world::SceneSerializer::FromJson(ReloadedWorld, Saved));
    CHECK(
        plana::core::ToCanonicalJsonText(plana::world::SceneSerializer::ToJson(ReloadedWorld)) ==
        plana::core::ToCanonicalJsonText(Saved)
    );
}

TEST_CASE("Declarative .scene.json diff-friendly round-trip and Runtime Live Hot-Reload", "[world][scene][hotreload]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const std::filesystem::path TemporaryContent = plana::test::MakeUniqueTemporaryPath("plana_hotreload_test");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "scenes", Ec);
    std::filesystem::create_directories(TemporaryContent / "tuning", Ec);

    plana::world::World SourceWorld(0xBEEFULL);
    SourceWorld.SetSceneName("lwc_hierarchy_test");

    const auto Parent = SourceWorld.Spawn("ConvoyLead");
    plana::world::TransformComponent ParentTransform{};
    ParentTransform.Position = plana::core::WorldPosition64{250000.0, 120.0, -180000.0};
    SourceWorld.AddOrReplace<plana::world::TransformComponent>(Parent, ParentTransform);
    SourceWorld.AddOrReplace<plana::world::MeshComponent>(Parent).MeshAssetPath =
        plana::core::MeshPath("engine://primitives/box");
    SourceWorld.AddOrReplace<plana::world::MaterialOverrideComponent>(Parent).TintColor =
        plana::core::Vec4{0.9f, 0.2f, 0.2f, 1.0f};

    const auto Child = SourceWorld.Spawn("RoofBeacon");
    SourceWorld.AddOrReplace<plana::world::TransformComponent>(
        Child,
        plana::world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 2.5, 0.0}}
    );  // Relative to the parent.
    SourceWorld.AddOrReplace<plana::world::ChildOfComponent>(
        Child,
        plana::world::ChildOfComponent{.Parent = SourceWorld.MakeRef(Parent)}
    );
    SourceWorld.SyncTransforms();
    const auto* ChildGlobal = SourceWorld.TryGet<plana::world::GlobalTransformComponent>(Child);
    REQUIRE(ChildGlobal != nullptr);
    REQUIRE(ChildGlobal->Position.X == Catch::Approx(250000.0));
    REQUIRE(ChildGlobal->Position.Y == Catch::Approx(122.5));
    REQUIRE(ChildGlobal->Position.Z == Catch::Approx(-180000.0));

    const plana::core::Json FirstSave = plana::world::SceneSerializer::ToJson(SourceWorld);
    plana::world::World ReloadedWorld(0xBEEFULL);
    REQUIRE(plana::world::SceneSerializer::FromJson(ReloadedWorld, FirstSave));
    const plana::core::Json SecondSave = plana::world::SceneSerializer::ToJson(ReloadedWorld);
    REQUIRE(plana::core::ToCanonicalJsonText(FirstSave) == plana::core::ToCanonicalJsonText(SecondSave));

    std::ofstream(TemporaryContent / "tuning" / "animation.json") << R"({"schema_version":1,"values":{}})";
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = TemporaryContent.generic_string();
    Config.EnableHotReload = true;
    REQUIRE(EngineRuntime.Initialize(Config));

    REQUIRE(EngineRuntime.GetVfs().WriteTextAtomic(
        "engine://scenes/live.scene.json",
        plana::core::ToCanonicalJsonText(plana::world::SceneSerializer::ToJson(SourceWorld))
    ));

    REQUIRE(EngineRuntime.LoadScene("engine://scenes/live.scene.json"));
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 3);

    plana::core::Json EditedScene = FirstSave;
    for (plana::core::Json& EntityJson : EditedScene["entities"].Elements()) {
        if (EntityJson["name"] == "ConvoyLead") {
            EntityJson["components"]["MaterialOverride"]["tint_color"] = {0.1, 0.9, 0.3, 1.0};
        }
    }
    EditedScene["entities"].PushBack({
        {"uuid", "018f3a10-0000-4000-8000-000000009999"},
        {"name", "HotAddedSphere"},
        {"components",
         {
             {"Tag", {{"tag", "Dynamic"}}},
             {"MaterialOverride",
              {{"material_asset_path", "engine://materials/checker"},
               {"tint_color", {0.2, 0.6, 1.0, 1.0}},
               {"uv_scale", {1.0, 1.0}}}},
             {"Mesh", {{"mesh_asset_path", "engine://primitives/sphere"}}},
             {"Transform",
              {{"position", {250004.0, 121.0, -180000.0}}, {"rotation", {0.0, 0.0, 0.0}}, {"scale", {1.0, 1.0, 1.0}}}},
         }},
    });
    REQUIRE(EngineRuntime.GetVfs()
                .WriteTextAtomic("engine://scenes/live.scene.json", plana::core::ToCanonicalJsonText(EditedScene)));
    REQUIRE(EngineRuntime.GetVfs().WriteTextAtomic(
        "engine://tuning/animation.json",
        R"({"schema_version":1,"values":{"lod_half_rate_distance_m":18.0,"lod_quarter_rate_distance_m":35.0}})"
    ));

    REQUIRE(EngineRuntime.StepFrame());
    REQUIRE(EngineRuntime.GetStats().HotReloadEventsApplied == 2);
    REQUIRE(EngineRuntime.GetWorld().GetAliveEntityCount() == 4);
    REQUIRE(EngineRuntime.GetWorld().FindEntityByName("HotAddedSphere").IsValid());
    CHECK(
        EngineRuntime.GetWorld()
            .TryGet<plana::world::TagComponent>(EngineRuntime.GetWorld().FindEntityByName("HotAddedSphere"))
            ->Tag == "Dynamic"
    );
    REQUIRE(
        EngineRuntime.GetWorld().GetTuning<plana::anim::AnimationTuningParams>().LodQuarterRateDistanceM ==
        Catch::Approx(35.0)
    );

    const auto CameraEntity = EngineRuntime.GetWorld().Spawn("FarCamera");
    plana::world::TransformComponent CameraTransform{};
    CameraTransform.Position = plana::core::WorldPosition64{250000.0, 123.0, -179992.0};
    CameraTransform.SetLookAt(plana::core::WorldPosition64{250000.0, 120.0, -180000.0});
    EngineRuntime.GetWorld().AddOrReplace<plana::world::TransformComponent>(CameraEntity, CameraTransform);
    EngineRuntime.GetWorld().AddOrReplace<plana::world::CameraComponent>(CameraEntity);

    const plana::render::RenderScene Extracted = EngineRuntime.BuildWorldRenderScene();
    REQUIRE(Extracted.Objects.size() == 2);
    for (const plana::render::RenderObject& Object : Extracted.Objects) {
        REQUIRE(Object.CookedMeshPath.IsEmpty());
        REQUIRE(Object.MaterialOverridePath.IsEmpty());
        const bool IsSphere = (Object.MeshKind == plana::render::RenderMeshKind::Sphere);
        REQUIRE((IsSphere || Object.MeshKind == plana::render::RenderMeshKind::Box));
        REQUIRE(Object.UseBindlessChecker == IsSphere);
    }
    const plana::core::Mat4 RelativeModel =
        Extracted.Objects[0].BuildCameraRelativeModelMatrix(Extracted.Camera.WorldOrigin);
    REQUIRE(std::abs(RelativeModel[3][0]) < 10.0f);
    REQUIRE(std::abs(RelativeModel[3][1]) < 10.0f);
    REQUIRE(std::abs(RelativeModel[3][2]) < 20.0f);

    EngineRuntime.Shutdown();
    std::filesystem::remove_all(TemporaryContent, Ec);
}

TEST_CASE("Engine axis convention: every entity faces -Z, right is +X, up is +Y", "[world][convention]") {
    using plana::core::Vec3;
    const auto Near = [](const Vec3& A, const Vec3& B) {
        return glm::length(A - B) < 1e-4f;
    };

    plana::world::TransformComponent Transform{};
    CHECK(Near(Transform.GetForward(), Vec3{0.0f, 0.0f, -1.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{1.0f, 0.0f, 0.0f}));
    CHECK(Near(Transform.GetUp(), Vec3{0.0f, 1.0f, 0.0f}));
    CHECK(Near(Transform.GetForward(), plana::core::Axis::Forward));
    CHECK(Near(Transform.GetRight(), plana::core::Axis::Right));
    CHECK(Near(glm::cross(Transform.GetForward(), Transform.GetUp()), Transform.GetRight()));

    Transform.Rotation = glm::angleAxis(glm::half_pi<float>(), Vec3{0.0f, 1.0f, 0.0f});
    CHECK(Near(Transform.GetForward(), Vec3{-1.0f, 0.0f, 0.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{0.0f, 0.0f, -1.0f}));
    CHECK(Near(Transform.GetForward(), plana::core::YawForward(glm::half_pi<float>())));

    Transform.Position = plana::core::WorldPosition64{1.0, 2.0, 3.0};
    Transform.SetLookAt(plana::core::WorldPosition64{1.0, 2.0, -7.0});
    CHECK(Near(Transform.GetForward(), Vec3{0.0f, 0.0f, -1.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{1.0f, 0.0f, 0.0f}));
    CHECK(Near(Transform.GetUp(), Vec3{0.0f, 1.0f, 0.0f}));
    CHECK(std::abs(Transform.Rotation.w) == Catch::Approx(1.0f).margin(1e-5f));
    Transform.SetLookAt(plana::core::WorldPosition64{1.0, 2.0, 13.0});
    CHECK(Near(Transform.GetForward(), Vec3{0.0f, 0.0f, 1.0f}));
    CHECK(Near(Transform.GetRight(), Vec3{-1.0f, 0.0f, 0.0f}));
    Transform.SetLookAt(plana::core::WorldPosition64{4.0, 6.0, 3.0});
    CHECK(Near(Transform.GetForward(), glm::normalize(Vec3{3.0f, 4.0f, 0.0f})));
    CHECK(Near(glm::cross(Transform.GetForward(), Transform.GetUp()), Transform.GetRight()));
    CHECK(Transform.GetUp().y > 0.0f);

    plana::world::World SceneWorld;
    for (const char* OldHeader :
         {R"("schema_version": 1, )", R"("schema_version": 2, )", R"("schema_version": 4, )", ""}) {
        const plana::core::Json OldScene = plana::test::ParseJsonText(
            std::string("{") + OldHeader +
            R"("entities": [{"uuid": "00000000-0000-4000-8000-00000000c002", "name": "Crate", "components": {}}]})"
        );
        const plana::core::Result<void> Refused = plana::world::SceneSerializer::FromJson(SceneWorld, OldScene);
        REQUIRE_FALSE(Refused);
        CHECK(Refused.error().Message.find("migrate_scenes.py") != std::string::npos);
    }

    const plana::core::Json CurrentCamera = plana::test::ParseJsonText(R"({"schema_version": 5, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000c003", "name": "NewCamera",
         "components": {"Camera": {}, "Transform": {"rotation": [0.0, 180.0, 0.0]}}}]})");
    REQUIRE(plana::world::SceneSerializer::FromJson(SceneWorld, CurrentCamera));
    const auto* CameraTransform =
        SceneWorld.TryGet<plana::world::TransformComponent>(SceneWorld.FindEntityByName("NewCamera"));
    REQUIRE(CameraTransform != nullptr);
    CHECK(Near(CameraTransform->GetForward(), Vec3{0.0f, 0.0f, 1.0f}));
    CHECK(
        plana::world::SceneSerializer::ToJson(SceneWorld).Find("schema_version")->AsI32() ==
        plana::world::SceneSerializer::CurrentSchemaVersion
    );
}

TEST_CASE("Child Transform is relative to the parent in position, rotation and scale", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    const world::EntityId Parent = TestWorld.Spawn("Parent");
    world::TransformComponent ParentTransform{};
    ParentTransform.Position = plana::core::WorldPosition64{10.0, 0.0, 0.0};
    ParentTransform.Rotation = glm::angleAxis(glm::half_pi<f32>(), plana::core::Vec3{0.0f, 1.0f, 0.0f});
    ParentTransform.Scale = plana::core::Vec3{2.0f, 2.0f, 2.0f};
    TestWorld.AddOrReplace<world::TransformComponent>(Parent, ParentTransform);

    const auto* ParentGlobal = TestWorld.TryGet<world::GlobalTransformComponent>(Parent);
    REQUIRE(ParentGlobal != nullptr);
    CHECK(ParentGlobal->Position.X == Catch::Approx(10.0));

    const world::EntityId Child = TestWorld.Spawn("Child");
    world::TransformComponent ChildTransform{};
    TestWorld.AddOrReplace<world::ChildOfComponent>(
        Child,
        world::ChildOfComponent{.Parent = TestWorld.MakeRef(Parent)}
    );
    ChildTransform.Position = plana::core::WorldPosition64{0.0, 0.0, 1.0};
    ChildTransform.Scale = plana::core::Vec3{0.5f, 1.0f, 3.0f};
    TestWorld.AddOrReplace<world::TransformComponent>(Child, ChildTransform);
    TestWorld.SyncTransforms();

    const auto* ChildGlobal = TestWorld.TryGet<world::GlobalTransformComponent>(Child);
    REQUIRE(ChildGlobal != nullptr);
    CHECK(ChildGlobal->Position.X == Catch::Approx(12.0).margin(1e-5));
    CHECK(ChildGlobal->Position.Z == Catch::Approx(0.0).margin(1e-5));
    CHECK(ChildGlobal->Scale.x == Catch::Approx(1.0f));
    CHECK(ChildGlobal->Scale.z == Catch::Approx(6.0f));
    CHECK(glm::dot(ChildGlobal->GetForward(), plana::core::Vec3{-1.0f, 0.0f, 0.0f}) == Catch::Approx(1.0f));

    const plana::core::Json Saved = world::SceneSerializer::ToJson(TestWorld);
    for (const plana::core::Json& Entry : (Saved["entities"]).Elements()) {
        CHECK_FALSE(Entry["components"].Contains("GlobalTransform"));
    }

    TestWorld.Remove<world::TransformComponent>(Child);
    CHECK_FALSE(TestWorld.Has<world::GlobalTransformComponent>(Child));
}

TEST_CASE("A root-only component refuses a parent at scene load", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    physics::PhysicsWorld::RegisterComponents(TestWorld);
    const plana::core::Json Scene = plana::test::ParseJsonText(R"({"schema_version": 5, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000e001", "name": "Cart", "components": {"Transform": {}}},
        {"uuid": "00000000-0000-4000-8000-00000000e002", "name": "Crate", "components": {
            "Transform": {},
            "ChildOf": {"parent": "00000000-0000-4000-8000-00000000e001"},
            "RigidBody": {}}}]})");
    const plana::core::Result<void> Refused = world::SceneSerializer::FromJson(TestWorld, Scene);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("RigidBody") != std::string::npos);

    const plana::core::Json OldScene = plana::test::ParseJsonText(R"({"schema_version": 3, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000e001", "name": "Cart", "components": {"Transform": {}}},
        {"uuid": "00000000-0000-4000-8000-00000000e002", "name": "Flag", "components": {
            "Transform": {"parent_uuid": "00000000-0000-4000-8000-00000000e001", "local_offset": [0, 1, 0]}}}]})");
    const plana::core::Result<void> RefusedOld = world::SceneSerializer::FromJson(TestWorld, OldScene);
    REQUIRE_FALSE(RefusedOld);
    CHECK(RefusedOld.error().Message.find("migrate_scenes.py") != std::string::npos);
}

TEST_CASE("World ApplyCommands handles cascading destroys and deep hierarchy SyncTransforms", "[world][ecs]") {
    plana::world::World TestWorld;
    const auto Root = TestWorld.Spawn("Root");
    const auto Child1 = TestWorld.Spawn("Child1");
    const auto Child2 = TestWorld.Spawn("Child2");
    const auto Child3 = TestWorld.Spawn("Child3");

    TestWorld.AddOrReplace<plana::world::TransformComponent>(
        Root,
        plana::world::TransformComponent{.Position = plana::core::WorldPosition64{10.0, 0.0, 0.0}}
    );

    TestWorld.AddOrReplace<plana::world::TransformComponent>(
        Child1,
        plana::world::TransformComponent{.Position = plana::core::WorldPosition64{1.0, 0.0, 0.0}}
    );
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(
        Child1,
        plana::world::ChildOfComponent{.Parent = TestWorld.MakeRef(Root)}
    );

    TestWorld.AddOrReplace<plana::world::TransformComponent>(
        Child2,
        plana::world::TransformComponent{.Position = plana::core::WorldPosition64{2.0, 0.0, 0.0}}
    );
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(
        Child2,
        plana::world::ChildOfComponent{.Parent = TestWorld.MakeRef(Child1)}
    );

    TestWorld.AddOrReplace<plana::world::TransformComponent>(
        Child3,
        plana::world::TransformComponent{.Position = plana::core::WorldPosition64{4.0, 0.0, 0.0}}
    );
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(
        Child3,
        plana::world::ChildOfComponent{.Parent = TestWorld.MakeRef(Child2)}
    );

    TestWorld.SyncTransforms();
    REQUIRE(TestWorld.Get<plana::world::GlobalTransformComponent>(Child3).Position.X == Catch::Approx(17.0));
    REQUIRE(TestWorld.Get<plana::world::TransformComponent>(Child3).Position.X == Catch::Approx(4.0));

    TestWorld.GetCommands().Despawn(Root);
    TestWorld.ApplyCommands();
    REQUIRE(TestWorld.GetAliveEntityCount() == 0);
}

TEST_CASE("Destroying an entity also destroys its children and their descendants", "[world][ecs]") {
    plana::world::World TestWorld;
    const auto Root = TestWorld.Spawn("Root");
    const auto Child = TestWorld.Spawn("Child");
    const auto Grandchild = TestWorld.Spawn("Grandchild");
    const auto Sibling = TestWorld.Spawn("Sibling");
    const auto OtherRoot = TestWorld.Spawn("OtherRoot");
    const auto OtherChild = TestWorld.Spawn("OtherChild");

    TestWorld.AddOrReplace<plana::world::TransformComponent>(Root);
    TestWorld.AddOrReplace<plana::world::TransformComponent>(Child);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(
        Child,
        plana::world::ChildOfComponent{.Parent = TestWorld.MakeRef(Root)}
    );
    TestWorld.AddOrReplace<plana::world::TransformComponent>(Grandchild);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(
        Grandchild,
        plana::world::ChildOfComponent{.Parent = TestWorld.MakeRef(Child)}
    );
    TestWorld.AddOrReplace<plana::world::TransformComponent>(Sibling);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(
        Sibling,
        plana::world::ChildOfComponent{.Parent = TestWorld.MakeRef(Root)}
    );
    TestWorld.AddOrReplace<plana::world::TransformComponent>(OtherRoot);
    TestWorld.AddOrReplace<plana::world::TransformComponent>(OtherChild);
    TestWorld.AddOrReplace<plana::world::ChildOfComponent>(
        OtherChild,
        plana::world::ChildOfComponent{.Parent = TestWorld.MakeRef(OtherRoot)}
    );

    const std::vector<plana::world::EntityId> Subtree = TestWorld.CollectWithDescendants(Root);
    REQUIRE(Subtree == std::vector<plana::world::EntityId>{Root, Child, Sibling, Grandchild});

    SECTION("Despawn") {
        REQUIRE(TestWorld.IsAlive(Child));
        TestWorld.Despawn(Child);
        REQUIRE_FALSE(TestWorld.IsAlive(Child));
        REQUIRE_FALSE(TestWorld.IsAlive(Grandchild));
        REQUIRE(TestWorld.IsAlive(Root));
        REQUIRE(TestWorld.IsAlive(Sibling));

        REQUIRE(TestWorld.IsAlive(Root));
        TestWorld.Despawn(Root);
        REQUIRE_FALSE(TestWorld.IsAlive(Sibling));
        TestWorld.Despawn(Root);
        REQUIRE_FALSE(TestWorld.IsAlive(Root));

        CHECK(TestWorld.IsAlive(OtherRoot));
        CHECK(TestWorld.IsAlive(OtherChild));
        CHECK(TestWorld.GetAliveEntityCount() == 2u);
    }
    SECTION("Commands.Despawn") {
        TestWorld.GetCommands().Despawn(Root);
        TestWorld.GetCommands().Despawn(Grandchild);  // already in Root's subtree: destroyed once
        TestWorld.ApplyCommands();
        for (const plana::world::EntityId Entity : Subtree) {
            REQUIRE_FALSE(TestWorld.IsAlive(Entity));
        }

        CHECK(TestWorld.IsAlive(OtherRoot));
        CHECK(TestWorld.IsAlive(OtherChild));
        CHECK(TestWorld.GetAliveEntityCount() == 2u);
    }
}

namespace {

struct QuestMarkerComponent {
    plana::i32 QuestStage = 1;
    plana::f32 TriggerRadius = 5.0f;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Description =
            plana::core::TypeBuilder<QuestMarkerComponent>()
                .Field("QuestStage", &QuestMarkerComponent::QuestStage)
                .Field("TriggerRadius", &QuestMarkerComponent::TriggerRadius)
                .Build();
        return Description;
    }
};

}  // namespace

TEST_CASE("Typed pool lookup stays local to each world across different registration orders", "[world][ecs]") {
    using namespace plana;
    world::World Source;
    world::World Target;
    auto& SourceMarkers = Source.RegisterComponent<QuestMarkerComponent>();
    physics::PhysicsWorld::RegisterComponents(Source);
    physics::PhysicsWorld::RegisterComponents(Target);
    REQUIRE(Target.FindPool<QuestMarkerComponent>() == nullptr);

    Source.CloneRegisteredComponentsTo(Target);
    auto* TargetMarkers = Target.FindPool<QuestMarkerComponent>();
    REQUIRE(TargetMarkers != nullptr);
    CHECK(TargetMarkers != &SourceMarkers);
    CHECK(TargetMarkers == &Target.RegisterComponent<QuestMarkerComponent>());
    CHECK(TargetMarkers == Target.FindPoolByName("QuestMarker"));
    CHECK(Target.FindPool<physics::RagdollComponent>() == Target.FindPoolByName("Ragdoll"));

    const world::EntityId Entity = Target.Spawn();
    Target.AddOrReplace<QuestMarkerComponent>(Entity).QuestStage = 7;
    CHECK(std::as_const(Target).Get<QuestMarkerComponent>(Entity).QuestStage == 7);
    CHECK(SourceMarkers.Size() == 0);
}

TEST_CASE("World generational Clear, transactional component patches, and custom SceneSerializer", "[world][scene]") {
    plana::world::World WorldA(0x999ULL);
    WorldA.RegisterComponent<QuestMarkerComponent>();

    const plana::world::EntityId FirstHandle = WorldA.Spawn("Hero");
    REQUIRE(WorldA.IsAlive(FirstHandle));
    REQUIRE(FirstHandle.Index == 0u);
    REQUIRE(FirstHandle.Generation == 1u);

    WorldA.Clear();
    REQUIRE_FALSE(WorldA.IsAlive(FirstHandle));

    const plana::world::EntityId Reallocated = WorldA.Spawn("HeroAfterClear");
    REQUIRE(Reallocated.Index == 0u);
    REQUIRE(Reallocated.Generation == 2u);
    REQUIRE_FALSE(WorldA.IsAlive(FirstHandle));
    REQUIRE(WorldA.IsAlive(Reallocated));

    plana::world::TransformComponent Transform{};
    Transform.Position = plana::core::WorldPosition64{0.0, 0.0, 0.0};
    Transform.SetLookAt(plana::core::WorldPosition64{0.0, 10.0, 0.0});
    WorldA.AddOrReplace<plana::world::TransformComponent>(Reallocated, Transform);
    REQUIRE(std::isfinite(Transform.Rotation.w));
    REQUIRE(Transform.GetForward().y == Catch::Approx(1.0f).margin(1e-4f));
    Transform.SetLookAt(plana::core::WorldPosition64{0.0, -10.0, 0.0});
    WorldA.Set(Reallocated, Transform);
    REQUIRE(std::isfinite(Transform.Rotation.w));
    REQUIRE(Transform.GetForward().y == Catch::Approx(-1.0f).margin(1e-4f));

    auto& Marker = WorldA.AddOrReplace<QuestMarkerComponent>(Reallocated);
    Marker.QuestStage = 3;
    Marker.TriggerRadius = 12.5f;

    const plana::core::Json InvalidMultiComponentPatch = {
        {"QuestMarker", {{"quest_stage", 99}}},
        {"NonExistentComponent", {{"foo", 1}}},
    };
    const plana::core::Result<void> Patched =
        WorldA.ApplyEntityComponentsJson(Reallocated, InvalidMultiComponentPatch, plana::core::FieldFilter::All);
    REQUIRE_FALSE(Patched);
    CHECK(Patched.error().Code == plana::core::ErrorCode::NotFound);
    REQUIRE(WorldA.Get<QuestMarkerComponent>(Reallocated).QuestStage == 3);

    const plana::core::Result<void> Removed =
        WorldA.RemoveEntityComponentsByName(Reallocated, {"QuestMarker", "UnknownComponent"});
    REQUIRE_FALSE(Removed);
    CHECK(Removed.error().Code == plana::core::ErrorCode::NotFound);
    REQUIRE(WorldA.Has<QuestMarkerComponent>(Reallocated));

    const plana::core::Json SavedScene = plana::world::SceneSerializer::ToJson(WorldA);
    plana::world::World WorldB(0x999ULL);
    WorldB.RegisterComponent<QuestMarkerComponent>();
    REQUIRE(plana::world::SceneSerializer::FromJson(WorldB, SavedScene));
    const auto LoadedHero = WorldB.FindEntityByName("HeroAfterClear");
    REQUIRE(LoadedHero.IsValid());
    REQUIRE(WorldB.Get<QuestMarkerComponent>(LoadedHero).TriggerRadius == Catch::Approx(12.5f));

    {
        auto Edited = WorldB.Get<plana::world::TransformComponent>(LoadedHero);
        Edited.Position = plana::core::WorldPosition64{42.0, 7.0, -3.0};
        WorldB.Set(LoadedHero, Edited);
    }
    plana::core::Json EditedScene = SavedScene;
    EditedScene["entities"][0]["components"]["QuestMarker"].Erase("trigger_radius");
    EditedScene["entities"][0]["components"]["QuestMarker"]["quest_stage"] = 7;
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(WorldB, EditedScene, &SavedScene));
    REQUIRE(WorldB.Get<QuestMarkerComponent>(LoadedHero).QuestStage == 7);
    REQUIRE(WorldB.Get<QuestMarkerComponent>(LoadedHero).TriggerRadius == Catch::Approx(5.0f));
    REQUIRE(WorldB.Get<plana::world::TransformComponent>(LoadedHero).Position.X == Catch::Approx(42.0));

    plana::core::Json DuplicateUuidScene = SavedScene;
    DuplicateUuidScene["entities"].PushBack(SavedScene["entities"][0]);
    REQUIRE_FALSE(plana::world::SceneSerializer::FromJson(WorldB, DuplicateUuidScene));
    REQUIRE(WorldB.GetAliveEntityCount() == 1);
}

namespace {

struct NonCopyableInvalidComponent {
    std::unique_ptr<plana::i32> Handle;
    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType();
};

struct UnreflectedInvalidComponent {
    plana::i32 Value = 0;
};

static_assert(plana::world::ReflectableComponent<QuestMarkerComponent>);
static_assert(plana::world::ReflectableComponent<plana::world::TransformComponent>);
static_assert(!plana::world::ReflectableComponent<NonCopyableInvalidComponent>);
static_assert(!plana::world::ReflectableComponent<UnreflectedInvalidComponent>);
static_assert(!plana::world::ReflectableComponent<QuestMarkerComponent*>);
static_assert(!plana::world::ReflectableComponent<const QuestMarkerComponent>);
static_assert(plana::world::AuthoringOnlyComponent<plana::world::TagComponent>);
static_assert(!plana::world::AuthoringOnlyComponent<plana::world::NameComponent>);

}  // namespace

TEST_CASE(
    "ECS contract guardrails: CloneRegisteredComponentsTo PoolsByType, FieldFlags, "
    "auto-ApplyCommands, and EntityRef camera targets",
    "[world][ecs][agent][guardrails]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    {
        plana::world::World SourceWorld(0x1234ULL);
        SourceWorld.RegisterComponent<QuestMarkerComponent>();

        plana::world::World ClonedWorld(0x5678ULL);
        SourceWorld.CloneRegisteredComponentsTo(ClonedWorld);

        const auto Entity = ClonedWorld.Spawn("ClonedQuestEntity");
        REQUIRE(ClonedWorld.ApplyEntityComponentsJson(
            Entity,
            {{"QuestMarker", {{"quest_stage", 5}, {"trigger_radius", 9.25f}}}},
            plana::core::FieldFilter::All
        ));

        const auto* TypedPtr = ClonedWorld.TryGet<QuestMarkerComponent>(Entity);
        REQUIRE(TypedPtr != nullptr);
        CHECK(TypedPtr->QuestStage == 5);
        CHECK(TypedPtr->TriggerRadius == Catch::Approx(9.25f));

        const plana::usize PoolCountBefore = ClonedWorld.GetRegisteredComponents().size();
        const auto Entity2 = ClonedWorld.Spawn("SecondQuestEntity");
        ClonedWorld.AddOrReplace<QuestMarkerComponent>(Entity2).QuestStage = 11;
        CHECK(ClonedWorld.GetRegisteredComponents().size() == PoolCountBefore);
        CHECK(ClonedWorld.FindPool<QuestMarkerComponent>()->Size() == 2u);

        REQUIRE_FALSE(ClonedWorld.IsIterating());
        plana::u32 VisitedPairs = 0;
        ClonedWorld.Each<QuestMarkerComponent>([&](plana::world::EntityId OuterEntity,
                                                   QuestMarkerComponent& OuterComponent) {
            CHECK(ClonedWorld.IsIterating());
            OuterComponent.QuestStage += 1;
            ClonedWorld.Each<QuestMarkerComponent>([&](plana::world::EntityId InnerEntity,
                                                       const QuestMarkerComponent&) {
                CHECK(ClonedWorld.IsIterating());
                if (OuterEntity != InnerEntity) {
                    ++VisitedPairs;
                }
            });
            CHECK(ClonedWorld.IsIterating());
        });
        REQUIRE_FALSE(ClonedWorld.IsIterating());
        CHECK(VisitedPairs == 2u);
    }

    {
        plana::runtime::Runtime Engine;
        plana::runtime::RuntimeConfig Config{};
        Config.Mode = plana::runtime::RuntimeMode::Headless;
        Config.Graphics = plana::runtime::GraphicsMode::Disabled;
        REQUIRE(Engine.Initialize(Config));

        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");

        const plana::core::Json SpawnResponse = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "entity_spawn"},
            {"params",
             {
                 {"name", "GuardrailTestActor"},
                 {"components",
                  {
                      {"Transform", {{"position", {0.0, 1.0, 0.0}}}},
                      {"CharacterController", {{"enabled", true}}},
                      {"CharacterMoveInput", {{"crouch", true}}},
                  }},
             }},
        });
        REQUIRE(SpawnResponse.Contains("result"));
        REQUIRE(Engine.StepFrame());

        const plana::core::Json QueryResponse = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 2},
            {"method", "world_query"},
            {"params",
             {{"name", "GuardrailTestActor"},
              {"schemas", {"CharacterController", "CharacterControllerRuntime", "CharacterMoveInput"}}}},
        });
        REQUIRE(QueryResponse.Contains("result"));
        REQUIRE(QueryResponse["result"]["entities"].Size() == 1u);

        const plana::core::Json& ActorComponents = QueryResponse["result"]["entities"][0]["components"];
        CHECK(ActorComponents["CharacterControllerRuntime"].Contains("state"));
        CHECK(ActorComponents["CharacterControllerRuntime"].Contains("is_grounded"));
        CHECK(ActorComponents["CharacterMoveInput"].Contains("crouch"));

        const plana::core::Json& Schemas = QueryResponse["result"]["schemas"];
        CHECK(Schemas["CharacterControllerRuntime"]["properties"]["is_grounded"]["readOnly"] == true);
        CHECK(Schemas["CharacterMoveInput"]["properties"]["crouch"]["readOnly"] == false);
        CHECK(Schemas["CharacterController"]["properties"]["enabled"]["readOnly"] == false);
        CHECK(Schemas["CharacterControllerRuntime"]["properties"]["is_grounded"]["x_transient"] == true);
        CHECK(Schemas["CharacterMoveInput"]["properties"]["crouch"]["x_transient"] == true);
        CHECK(Schemas["CharacterController"]["properties"]["enabled"]["x_transient"] == false);

        const plana::core::Json BadTelemetryPatch = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 3},
            {"method", "entity_patch"},
            {"params",
             {
                 {"uuid", plana::test::UuidOfNamed(Engine.GetWorld(), "GuardrailTestActor")},
                 {"components",
                  {
                      {"CharacterController", {{"capsule_radius_m", 0.5f}}},
                      {"CharacterControllerRuntime", {{"is_grounded", false}}},
                  }},
             }},
        });
        REQUIRE(BadTelemetryPatch.Contains("error"));
        const auto ActorEntity = Engine.GetWorld().FindEntityByName("GuardrailTestActor");
        REQUIRE(ActorEntity.IsValid());
        CHECK(
            Engine.GetWorld().Get<plana::physics::CharacterControllerComponent>(ActorEntity).CapsuleRadiusM ==
            plana::physics::CharacterControllerComponent{}.CapsuleRadiusM
        );

        const plana::core::Json SceneJson = plana::world::SceneSerializer::ToJson(Engine.GetWorld());
        const plana::core::Json& SavedCharacterJson = SceneJson["entities"][0]["components"]["CharacterController"];
        CHECK_FALSE(SavedCharacterJson.Contains("is_grounded"));
        CHECK_FALSE(SavedCharacterJson.Contains("sprint_held"));

        plana::core::Json TamperedScene = SceneJson;
        TamperedScene["entities"][0]["components"]["CharacterController"]["is_grounded"] = true;
        REQUIRE_FALSE(plana::world::SceneSerializer::FromJson(Engine.GetWorld(), TamperedScene));

        const auto EphemeralEntity = Engine.GetWorld().Spawn("QueuedInTestSystem");
        REQUIRE(Engine.GetWorld().IsAlive(EphemeralEntity));
        bool WasFlushedByPhysicsStage = false;
        const plana::test::ScopedTestSystem PrePhysicsHook(
            Engine,
            {
                .Name = "test.queue_despawn",
                .Stage = plana::world::SystemStage::PrePhysics,
                .Run = [&](plana::world::SystemContext&) {
                    if (Engine.GetWorld().IsAlive(EphemeralEntity)) {
                        Engine.GetWorld().GetCommands().Despawn(EphemeralEntity);
                    }
                },
            }
        );
        const plana::test::ScopedTestSystem PhysicsHook(
            Engine,
            {
                .Name = "test.check_flushed",
                .Stage = plana::world::SystemStage::Physics,
                .Run = [&](plana::world::SystemContext&) {
                    WasFlushedByPhysicsStage = !Engine.GetWorld().IsAlive(EphemeralEntity);
                },
            }
        );
        REQUIRE(Engine.StepFrame());
        CHECK(WasFlushedByPhysicsStage);
        CHECK_FALSE(Engine.GetWorld().IsAlive(EphemeralEntity));

        const auto TargetA = Engine.GetWorld().Spawn("TwinTarget");
        const auto TargetB = Engine.GetWorld().Spawn("TwinTarget");
        Engine.GetWorld().AddOrReplace<plana::world::TransformComponent>(
            TargetA,
            plana::world::TransformComponent{.Position = plana::core::WorldPosition64{-50.0, 0.0, 0.0}}
        );
        Engine.GetWorld().AddOrReplace<plana::world::TransformComponent>(
            TargetB,
            plana::world::TransformComponent{.Position = plana::core::WorldPosition64{50.0, 0.0, 0.0}}
        );

        const auto CameraEntity = Engine.GetWorld().Spawn("RigCamera");
        Engine.GetWorld().AddOrReplace<plana::world::TransformComponent>(CameraEntity);
        Engine.GetWorld().AddOrReplace<plana::world::CameraComponent>(CameraEntity);
        auto& Rig = Engine.GetWorld().AddOrReplace<plana::gameplay::ThirdPersonCameraComponent>(CameraEntity);
        Rig.Target = Engine.GetWorld().MakeRef(TargetB);

        REQUIRE(Engine.StepFrame());
        CHECK(Engine.GetWorld().Resolve(std::as_const(Rig).Target) == TargetB);
        CHECK(Engine.GetWorld().Get<plana::world::TransformComponent>(CameraEntity).Position.X > 40.0);

        Engine.Shutdown();
    }
}

TEST_CASE("Meta-contract audit across all registered engine ECS components", "[world][ecs][reflection][guardrails]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    REQUIRE(Engine.Initialize(Config));

    const plana::world::World& RuntimeWorld = Engine.GetWorld();
    const auto Registered = RuntimeWorld.GetRegisteredComponents();
    REQUIRE(Registered.size() >= 18u);

    plana::world::World StagingWorld(0xA0D17ULL);
    RuntimeWorld.CloneRegisteredComponentsTo(StagingWorld);
    REQUIRE(StagingWorld.GetRegisteredComponents().size() == Registered.size());

    const auto ProbeEntity = StagingWorld.Spawn("MetaAuditEntity");
    std::unordered_set<std::string> ComponentNames;

    for (const plana::core::TypeDescriptor* Description : Registered) {
        REQUIRE(Description != nullptr);
        INFO("Auditing ECS component: " << Description->Name);
        CHECK_FALSE(Description->Name.empty());
        CHECK(Description->SizeBytes > 0u);
        CHECK(static_cast<bool>(Description->EditCopyThenCommit));
        CHECK(ComponentNames.insert(Description->Name).second);
        std::unordered_set<std::string> JsonKeys;
        std::unordered_set<std::string> CppNames;
        std::vector<std::string> FeatureToggles;

        for (const plana::core::FieldDescriptor& Field : Description->Fields) {
            INFO("Field: " << Description->Name << "." << Field.JsonKey);
            CHECK_FALSE(Field.JsonKey.empty());
            CHECK_FALSE(Field.CppName.empty());
            CHECK(JsonKeys.insert(Field.JsonKey).second);
            CHECK(CppNames.insert(Field.CppName).second);
            CHECK(static_cast<bool>(Field.ReadJson));
            CHECK(static_cast<bool>(Field.AssignJson));

            if (Field.Kind == plana::core::FieldKind::Enum) {
                CHECK_FALSE(Field.EnumOptions.empty());
            }
            if (Field.Kind == plana::core::FieldKind::Bool && Field.CppName.starts_with("Enable") &&
                Field.CppName != "Enabled") {
                FeatureToggles.push_back(Field.CppName);
            }

            if (Field.PassesFilter(plana::core::FieldFilter::Saved)) {
                CHECK_FALSE(Field.JsonKey.ends_with("_entity_name"));
                CHECK_FALSE(Field.JsonKey.ends_with("_entity_uuid"));
            }
        }

        {
            INFO(
                "Component " << Description->Name
                             << " has several Enable* feature switches; split each feature into its "
                             << "own component (docs/ARCHITECTURE.md component split rule)"
            );
            CHECK(FeatureToggles.size() <= 1u);
        }

        const auto* RegisteredPool = StagingWorld.FindPoolByName(Description->Name);
        REQUIRE(RegisteredPool != nullptr);
        auto ClonedPool = RegisteredPool->CloneEmpty();
        REQUIRE(ClonedPool != nullptr);
        ClonedPool->AddDefaultIfMissing(ProbeEntity);
        REQUIRE(ClonedPool->Contains(ProbeEntity));
        if (!RegisteredPool->HasWriteOwner()) {
            REQUIRE(StagingWorld.ApplyEntityComponentsJson(
                ProbeEntity,
                plana::core::Json{{Description->Name, plana::core::Json::MakeObject()}},
                plana::core::FieldFilter::All
            ));
        }

        const plana::core::Json DefaultSerialized =
            plana::test::ValueOf(ClonedPool->SerializeEntityJson(ProbeEntity, plana::core::FieldFilter::Saved));
        CHECK(ClonedPool->ValidatePatchJson(ProbeEntity, DefaultSerialized, plana::core::FieldFilter::Saved));
        CHECK(ClonedPool->ValidatePatchJson(ProbeEntity, DefaultSerialized, plana::core::FieldFilter::Editable));
    }

    const auto* PrefabPool = StagingWorld.FindPoolByName("Prefab");
    REQUIRE(PrefabPool != nullptr);
    REQUIRE(PrefabPool->Contains(ProbeEntity));
    REQUIRE(StagingWorld.RemoveEntityComponentsByName(ProbeEntity, {"Prefab"}));
    for (const plana::core::TypeDescriptor* Description : Registered) {
        for (const std::string& Conflicting : Description->ConflictingComponents) {
            const auto* ConflictingPool = StagingWorld.FindPoolByName(Conflicting);
            REQUIRE(ConflictingPool != nullptr);
            if (ConflictingPool->Contains(ProbeEntity)) {
                REQUIRE(StagingWorld.RemoveEntityComponentsByName(ProbeEntity, {Conflicting}));
            }
        }
    }
    const plana::core::Json FullScene = plana::world::SceneSerializer::ToJson(StagingWorld);
    plana::world::World ReloadedWorld(0xA0D17ULL);
    RuntimeWorld.CloneRegisteredComponentsTo(ReloadedWorld);
    REQUIRE(plana::world::SceneSerializer::FromJson(ReloadedWorld, FullScene));
    CHECK(
        plana::core::ToCanonicalJsonText(plana::world::SceneSerializer::ToJson(ReloadedWorld)) ==
        plana::core::ToCanonicalJsonText(FullScene)
    );

    Engine.Shutdown();
}

TEST_CASE(
    "Static audit of all declarative scene and config JSON files (engine and game content roots)",
    "[world][scene][tuning][guardrails]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

#if defined(PLANA_TEST_CONTENT_DIR)
    const std::filesystem::path ContentRoot{PLANA_TEST_CONTENT_DIR};
#else
    const std::filesystem::path ContentRoot = std::filesystem::current_path() / "content";
#endif
    REQUIRE(std::filesystem::exists(ContentRoot));

    plana::runtime::Runtime Engine;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = ContentRoot.generic_string();
    Config.EnableHotReload = false;
    REQUIRE(Engine.Initialize(Config));

    const plana::platform::VirtualFileSystem& Vfs = Engine.GetVfs();

    const std::vector<std::unique_ptr<plana::gameplay::IGameModule>> OwnedGameModules =
        plana::games::CreateAllGameModules();
    std::map<std::string, plana::gameplay::IGameModule*, std::less<>> GameModules;
    for (const std::unique_ptr<plana::gameplay::IGameModule>& OwnedModule : OwnedGameModules) {
        REQUIRE(OwnedModule != nullptr);
        const auto [Iterator, Inserted] = GameModules.emplace(std::string(OwnedModule->GetName()), OwnedModule.get());
        CHECK(Inserted);
    }
    struct ContentRootToAudit {
        std::filesystem::path Root;
        std::string Prefix;
        plana::gameplay::IGameModule* Module = nullptr;
    };
    std::vector<ContentRootToAudit> Roots{{.Root = ContentRoot, .Prefix = "engine://"}};
    for (const auto& Game : std::filesystem::directory_iterator(ContentRoot.parent_path() / "games")) {
        if (std::filesystem::is_directory(Game.path() / "content")) {
            const auto Found = GameModules.find(Game.path().filename().generic_string());
            INFO("game project without a module in this audit: " << Game.path().filename().generic_string());
            REQUIRE(Found != GameModules.end());
            Roots.push_back({
                .Root = Game.path() / "content",
                .Prefix = (Game.path() / "content").generic_string() + "/",
                .Module = Found->second,
            });
        }
    }
    const std::filesystem::path TestGameRoot = plana::test::GetTestGameContentDirectory();
    Roots.push_back({.Root = TestGameRoot, .Prefix = TestGameRoot.generic_string() + "/"});

    plana::u32 CheckedScenes = 0;
    for (const auto& [Root, Prefix, Module] : Roots) {
        if (!std::filesystem::is_directory(Root / "scenes")) {
            continue;
        }
        for (const auto& Entry : std::filesystem::directory_iterator(Root / "scenes")) {
            if (!Entry.is_regular_file()) {
                continue;
            }
            const std::string FileName = Entry.path().filename().generic_string();
            if (!FileName.ends_with(".scene.json")) {
                continue;
            }
            std::string LogicalPath = Prefix;
            LogicalPath += "scenes/";
            LogicalPath += FileName;
            INFO("Validating scene file: " << LogicalPath);

            plana::platform::VirtualFileSystem GameVfs;
            const bool IsGameRoot = Root != ContentRoot;
            if (IsGameRoot) {
                GameVfs.Initialize({
                    .CustomContentRoot = ContentRoot.generic_string(),
                    .GameContentRoot = Root.generic_string(),
                });
            }
            const plana::platform::VirtualFileSystem& SceneVfs = IsGameRoot ? GameVfs : Vfs;
            plana::world::World Staging(0x5CE4EULL);
            Staging.GetPrefabs().SetFileSystem(&SceneVfs);
            Engine.GetWorld().CloneRegisteredComponentsTo(Staging);
            if (Module != nullptr) {
                // Clones carry component types, not resources; a game naming its UI actions needs this one.
                Staging.SetResource(plana::gameplay::UiActionNames{});
                plana::gameplay::GameComponentRegistrar Registrar(Staging);
                Module->OnRegisterComponents(Registrar);
            }
            const plana::core::Result<void> Loaded =
                plana::world::SceneSerializer::LoadSceneFile(Staging, SceneVfs, LogicalPath);
            INFO((Loaded ? std::string() : Loaded.error().Message));
            CHECK(Loaded);
            ++CheckedScenes;
        }
    }
    CHECK(CheckedScenes >= 4u);

    for ([[maybe_unused]] const auto& [Root, Prefix, Module] : Roots) {
        if (!std::filesystem::is_directory(Root / "tuning")) {
            continue;
        }
        for (const auto& Entry : std::filesystem::directory_iterator(Root / "tuning")) {
            if (!Entry.is_regular_file() || Entry.path().extension() != ".json") {
                continue;
            }
            const std::string FileName = Entry.path().filename().generic_string();
            std::string LogicalPath = Prefix;
            LogicalPath += "tuning/";
            LogicalPath += FileName;
            INFO("Validating tuning file: " << LogicalPath);

            const plana::core::Result<std::string> RawTextRead = Vfs.ReadText(LogicalPath);
            REQUIRE(RawTextRead);
            const std::string& RawText = *RawTextRead;
            const plana::core::Result<plana::core::Json> MaybeParsed = plana::core::Json::Parse(RawText);
            REQUIRE(MaybeParsed.has_value());
            const plana::core::Json Parsed = MaybeParsed.value_or(plana::core::Json());
            REQUIRE(Parsed.IsObject());

            const std::string Stem = Entry.path().stem().generic_string();
            if (Engine.GetWorld().FindTuning(Stem) != nullptr) {
                plana::world::World Loaded;
                plana::runtime::Runtime::RegisterEngineComponents(Loaded);
                const plana::world::TuningSlot* const Slot = Loaded.FindTuning(Stem);
                REQUIRE(Slot != nullptr);
                CHECK(plana::world::LoadTuningFile(Loaded, Stem, Vfs, LogicalPath));
                const plana::core::Json* const ValuesFound = Parsed.Find("values");
                const plana::core::Json FileValues =
                    ValuesFound != nullptr ? *ValuesFound : plana::core::Json::MakeObject();
                for (const auto& [Key, FileValue] : FileValues.Members()) {
                    INFO(
                        "Tuning field '" << Key
                                         << "' repeats its C++ default; a config file holds only changed values "
                                            "(AGENTS.md rule `tuning-single-source`)."
                    );
                    const plana::core::Json* const Default = Slot->Defaults.Find(Key);
                    CHECK((Default == nullptr || *Default != FileValue));
                }
            } else {
                FAIL("No loader checks config file " << LogicalPath << "; add it to this audit.");
            }
        }
    }

    Engine.Shutdown();
}

TEST_CASE("A Uuid already in use is refused, never merged into the existing entity", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    const plana::core::Uuid CrateId = plana::core::Uuid::FromSeed(91u, 1u);
    const world::EntityId Crate = TestWorld.SpawnWithUuid("Crate", CrateId);
    REQUIRE(Crate.IsValid());

    CHECK_FALSE(TestWorld.SpawnWithUuid("Imposter", CrateId).IsValid());
    CHECK_FALSE(TestWorld.SpawnWithUuid("Zero", plana::core::Uuid{}).IsValid());
    CHECK(TestWorld.GetAliveEntityCount() == 1u);
    REQUIRE(TestWorld.TryGet<world::NameComponent>(Crate) != nullptr);
    CHECK(TestWorld.Get<world::NameComponent>(Crate).Name == "Crate");

    REQUIRE(TestWorld.IsAlive(Crate));
    TestWorld.Despawn(Crate);
    CHECK(TestWorld.SpawnWithUuid("Crate", CrateId).IsValid());
}

TEST_CASE("Seeded entity Uuids repeat per seed, differ per namespace, and edit Uuids are random", "[world][ecs]") {
    using namespace plana;

    constexpr u64 Seed = 0x5EEDu;
    world::World First(Seed);
    world::World Second(Seed);
    const plana::core::Uuid FirstA = First.GetUuid(First.Spawn());
    const plana::core::Uuid FirstB = First.GetUuid(First.Spawn());
    CHECK(First.GetUuidCounter() == 2u);

    CHECK(FirstA == plana::core::Uuid::FromSeed(Seed, 1u));
    CHECK(Second.GetUuid(Second.Spawn()) == FirstA);

    world::World Client(Seed);
    Client.SetUuidNamespace(2u);
    const plana::core::Uuid ClientA = Client.GetUuid(Client.Spawn());
    CHECK(ClientA != FirstA);
    CHECK(ClientA != FirstB);

    First.Clear();
    CHECK(First.GetUuidCounter() == 0u);
    CHECK(First.GetUuid(First.Spawn()) == FirstA);

    const plana::core::Uuid RandomA = plana::core::Uuid::NewRandom();
    const plana::core::Uuid RandomB = plana::core::Uuid::NewRandom();
    CHECK(RandomA.IsValid());
    CHECK(RandomA != RandomB);
    CHECK(((RandomA.High >> 12u) & 0xFu) == 4u);
    CHECK((RandomA.Low >> 62u) == 2u);
}

TEST_CASE("EntityRef saves only the Uuid and re-resolves a stale EntityId cache", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    gameplay::RegisterCameraRigComponents(TestWorld);

    const plana::core::Uuid PlayerId = plana::core::Uuid::FromSeed(77u, 1u);
    const world::EntityId Player = TestWorld.SpawnWithUuid("Player", PlayerId);
    const world::EntityId Camera = TestWorld.Spawn("Camera");

    world::EntityRef Ref = TestWorld.MakeRef(Player);
    CHECK(Ref.Id == PlayerId);
    CHECK(Ref.Entity == Player);
    CHECK(TestWorld.Resolve(Ref) == Player);
    CHECK_FALSE(TestWorld.Resolve(world::EntityRef{}).IsValid());

    REQUIRE(TestWorld.IsAlive(Player));
    TestWorld.Despawn(Player);
    CHECK_FALSE(TestWorld.Resolve(std::as_const(Ref)).IsValid());

    const world::EntityId Reloaded = TestWorld.SpawnWithUuid("Player", PlayerId);
    CHECK(TestWorld.Resolve(Ref) == Reloaded);
    CHECK(Ref.Entity == Reloaded);

    auto& Rig = TestWorld.AddOrReplace<gameplay::ThirdPersonCameraComponent>(Camera);
    Rig.Target = Ref;
    const plana::core::Json Saved = TestWorld.SerializeEntity(Camera, plana::core::FieldFilter::Saved);
    REQUIRE(Saved["components"]["ThirdPersonCamera"]["target"] == PlayerId.ToString());

    const plana::core::Uuid OtherId = plana::core::Uuid::FromSeed(77u, 2u);
    REQUIRE(TestWorld.ApplyEntityComponentsJson(
        Camera,
        plana::core::Json{{"ThirdPersonCamera", {{"target", OtherId.ToString()}}}},
        plana::core::FieldFilter::All
    ));
    const auto* Patched = TestWorld.TryGet<gameplay::ThirdPersonCameraComponent>(Camera);
    REQUIRE(Patched != nullptr);
    CHECK(Patched->Target.Id == OtherId);
    CHECK_FALSE(Patched->Target.Entity.IsValid());

    CHECK_FALSE(TestWorld.ApplyEntityComponentsJson(
        Camera,
        plana::core::Json{{"ThirdPersonCamera", {{"target_entity_name", "Player"}}}},
        plana::core::FieldFilter::All
    ));
}

TEST_CASE("Required components: edits that leave one missing are refused, listing every missing one", "[world][ecs]") {
    using namespace plana;

    world::World TestWorld;
    const core::Json LensOnly = test::ParseJsonText(R"({"Projection": {}, "Exposure": {}})");
    const std::string Missing = TestWorld.FindComponentRuleErrors(world::EntityId{}, LensOnly);
    CHECK(Missing.find("Projection needs Camera") != std::string::npos);
    CHECK(Missing.find("Exposure needs Camera") != std::string::npos);

    const core::Json FullCamera =
        test::ParseJsonText(R"({"Camera": {}, "Transform": {}, "Projection": {}, "Exposure": {}})");
    CHECK(TestWorld.FindComponentRuleErrors(world::EntityId{}, FullCamera).empty());

    const world::EntityId Camera = TestWorld.Spawn("Camera");
    TestWorld.AddOrReplace<world::TransformComponent>(Camera);
    TestWorld.AddOrReplace<world::CameraComponent>(Camera);
    CHECK(TestWorld.FindComponentRuleErrors(Camera).empty());
    const std::vector<std::string> RemoveTransform{"Transform"};
    CHECK(
        TestWorld.FindComponentRuleErrors(Camera, {}, RemoveTransform).find("Camera needs Transform") !=
        std::string::npos
    );
    const std::vector<std::string> RemoveBoth{"Transform", "Camera"};
    CHECK(TestWorld.FindComponentRuleErrors(Camera, {}, RemoveBoth).empty());

    CHECK(TestWorld.RecheckComponentRules().empty());
    const world::EntityId Lens = TestWorld.Spawn("Lens");
    TestWorld.AddOrReplace<world::ProjectionComponent>(Lens);
    CHECK(TestWorld.RecheckComponentRules().find("Projection needs Camera") != std::string::npos);
    CHECK(TestWorld.RecheckComponentRules().empty());

    world::World SceneWorld;
    const core::Json LensScene = test::ParseJsonText(R"({"schema_version": 5, "entities": [
        {"uuid": "00000000-0000-4000-8000-00000000c010", "name": "Lens",
         "components": {"Transform": {}, "Projection": {}}}]})");
    const plana::core::Result<void> Refused = world::SceneSerializer::FromJson(SceneWorld, LensScene);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("Projection needs Camera") != std::string::npos);
    CHECK_FALSE(SceneWorld.FindEntityByName("Lens").IsValid());
}

TEST_CASE("Free slots and queries keep entity order after mixed reuse and clear", "[world][ecs]") {
    using namespace plana;
    world::World Target;
    std::vector<world::EntityId> Original;
    for (u32 Index = 0; Index < 8; ++Index) {
        Original.push_back(Target.Spawn());
        Target.AddOrReplace<world::TagComponent>(Original.back());
    }
    for (const u32 Index : {5u, 1u, 7u, 0u, 3u}) {
        REQUIRE(Target.IsAlive(Original[Index]));
        Target.Despawn(Original[Index]);
    }
    for (const u32 Index : {0u, 1u, 3u, 5u}) {
        const auto Replacement = Target.Spawn();
        CHECK(Replacement.Index == Index);
        CHECK_FALSE(Target.IsAlive(Original[Index]));
        Target.AddOrReplace<world::TagComponent>(Replacement);
    }
    u32 Calls = 0;
    const auto First = Target.Find<world::TagComponent>([&](world::EntityId, const world::TagComponent&) {
        ++Calls;
        return true;
    });
    CHECK(Calls == 1);
    CHECK(First.Index == 0);
    std::vector<u32> Order;
    Target.Each<world::TagComponent>([&](world::EntityId Entity, const world::TagComponent&) {
        Order.push_back(Entity.Index);
    });
    CHECK(Order == std::vector<u32>{0, 1, 2, 3, 4, 5, 6});
    Target.Remove<world::TagComponent>(First);
    CHECK(Target.Find<world::TagComponent>().Index == 1u);
    Target.AddOrReplace<world::TagComponent>(First);
    CHECK(Target.Find<world::TagComponent>() == First);
    Target.Clear();
    CHECK_FALSE(Target.Find<world::TagComponent>().IsValid());
    for (u32 Index = 0; Index < 8; ++Index) {
        CHECK(Target.Spawn().Index == Index);
    }
    CHECK_FALSE(Target.IsAlive(First));
}

TEST_CASE("Component membership owns ordering through swaps, same-size changes and clear", "[world][ecs]") {
    using namespace plana;
    world::World World;
    auto& Pool = World.RegisterComponent<world::TagComponent>();
    const auto A = World.Spawn();
    const auto B = World.Spawn();
    const auto C = World.Spawn();
    const auto D = World.Spawn();
    for (const auto Entity : {C, A, B}) {
        World.AddOrReplace<world::TagComponent>(Entity);
    }
    CHECK(std::ranges::equal(Pool.GetOrderedEntities(), std::array{A, B, C}));
    const u64 Before = Pool.GetMembershipRevision();
    World.AddOrReplace<world::TagComponent>(B).Tag = "updated";
    CHECK(Pool.GetMembershipRevision() == Before);
    World.Remove<world::TagComponent>(C);
    World.AddOrReplace<world::TagComponent>(D);
    CHECK(Pool.GetMembershipRevision() != Before);
    CHECK(std::ranges::equal(Pool.GetOrderedEntities(), std::array{A, B, D}));
    World.Clear();
    CHECK(Pool.GetOrderedEntities().empty());
    const auto New = World.Spawn();
    World.AddOrReplace<world::TagComponent>(New);
    CHECK(std::ranges::equal(Pool.GetOrderedEntities(), std::array{New}));
}
