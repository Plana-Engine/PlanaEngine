#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>
#include <vector>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestSystem.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/SpringBoneSolver.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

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

    std::ofstream(TemporaryContent / "tuning" / "spring_bone.json") << R"({"SchemaVersion":1,"Values":{}})";
    plana::runtime::Runtime EngineRuntime;
    plana::runtime::RuntimeConfig Config{};
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Off;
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
    for (plana::core::Json& EntityJson : EditedScene["Entities"].Elements()) {
        if (EntityJson["Name"] == "ConvoyLead") {
            EntityJson["Components"]["MaterialOverride"]["TintColor"] = {0.1, 0.9, 0.3, 1.0};
        }
    }
    EditedScene["Entities"].PushBack({
        {"Uuid", "018f3a10-0000-4000-8000-000000009999"},
        {"Name", "HotAddedSphere"},
        {"Components",
         {
             {"Tag", {{"Tag", "Dynamic"}}},
             {"MaterialOverride",
              {{"MaterialAssetPath", "engine://materials/checker"},
               {"TintColor", {0.2, 0.6, 1.0, 1.0}},
               {"UvScale", {1.0, 1.0}}}},
             {"Mesh", {{"MeshAssetPath", "engine://primitives/sphere"}}},
             {"Transform",
              {{"Position", {250004.0, 121.0, -180000.0}}, {"Rotation", {0.0, 0.0, 0.0}}, {"Scale", {1.0, 1.0, 1.0}}}},
         }},
    });
    REQUIRE(EngineRuntime.GetVfs()
                .WriteTextAtomic("engine://scenes/live.scene.json", plana::core::ToCanonicalJsonText(EditedScene)));
    REQUIRE(EngineRuntime.GetVfs().WriteTextAtomic(
        "engine://tuning/spring_bone.json",
        R"({"SchemaVersion":1,"Values":{"ReferenceRateHz":18.0,"MaxTailSpeedMps":35.0}})"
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
        EngineRuntime.GetWorld().GetTuning<plana::anim::SpringBoneTuningParams>().MaxTailSpeedMps == Catch::Approx(35.0)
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
            {{"QuestMarker", {{"QuestStage", 5}, {"TriggerRadius", 9.25f}}}},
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
        Config.Graphics = plana::runtime::GraphicsMode::Off;
        REQUIRE(Engine.Initialize(Config));

        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");

        const plana::core::Json SpawnResponse = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "entity_spawn"},
            {"params",
             {
                 {"Name", "GuardrailTestActor"},
                 {"Components",
                  {
                      {"Transform", {{"Position", {0.0, 1.0, 0.0}}}},
                      {"CharacterController", {{"Enabled", true}}},
                      {"CharacterMoveInput", {{"Crouch", true}}},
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
             {{"Name", "GuardrailTestActor"},
              {"Schemas", {"CharacterController", "CharacterControllerRuntime", "CharacterMoveInput"}}}},
        });
        REQUIRE(QueryResponse.Contains("result"));
        REQUIRE(QueryResponse["result"]["Entities"].Size() == 1u);

        const plana::core::Json& ActorComponents = QueryResponse["result"]["Entities"][0]["Components"];
        CHECK(ActorComponents["CharacterControllerRuntime"].Contains("State"));
        CHECK(ActorComponents["CharacterControllerRuntime"].Contains("IsGrounded"));
        CHECK(ActorComponents["CharacterMoveInput"].Contains("Crouch"));

        const plana::core::Json& Schemas = QueryResponse["result"]["Schemas"];
        CHECK(Schemas["CharacterControllerRuntime"]["properties"]["IsGrounded"]["readOnly"] == true);
        CHECK(Schemas["CharacterMoveInput"]["properties"]["Crouch"]["readOnly"] == false);
        CHECK(Schemas["CharacterController"]["properties"]["Enabled"]["readOnly"] == false);
        CHECK(Schemas["CharacterControllerRuntime"]["properties"]["IsGrounded"]["x_transient"] == true);
        CHECK(Schemas["CharacterMoveInput"]["properties"]["Crouch"]["x_transient"] == true);
        CHECK(Schemas["CharacterController"]["properties"]["Enabled"]["x_transient"] == false);

        const plana::core::Json BadTelemetryPatch = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 3},
            {"method", "entity_patch"},
            {"params",
             {
                 {"Uuid", plana::test::UuidOfNamed(Engine.GetWorld(), "GuardrailTestActor")},
                 {"Components",
                  {
                      {"CharacterController", {{"CapsuleRadiusM", 0.5f}}},
                      {"CharacterControllerRuntime", {{"IsGrounded", false}}},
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
        const plana::core::Json& SavedCharacterJson = SceneJson["Entities"][0]["Components"]["CharacterController"];
        CHECK_FALSE(SavedCharacterJson.Contains("IsGrounded"));
        CHECK_FALSE(SavedCharacterJson.Contains("SprintHeld"));

        plana::core::Json TamperedScene = SceneJson;
        TamperedScene["Entities"][0]["Components"]["CharacterController"]["IsGrounded"] = true;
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
    Config.Graphics = plana::runtime::GraphicsMode::Off;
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
        CHECK(static_cast<bool>(Description->EditCopyThenCommit));
        CHECK(ComponentNames.insert(Description->Name).second);
        std::unordered_set<std::string> FieldNames;
        std::vector<std::string> FeatureToggles;

        for (const plana::core::FieldDescriptor& Field : Description->Fields) {
            INFO("Field: " << Description->Name << "." << Field.Name);
            CHECK(FieldNames.insert(Field.Name).second);

            if (Field.Kind == plana::core::FieldKind::Enum) {
                CHECK_FALSE(Field.EnumOptions.empty());
            }
            if (Field.Kind == plana::core::FieldKind::Bool && Field.Name.starts_with("Enable") &&
                Field.Name != "Enabled") {
                FeatureToggles.push_back(Field.Name);
            }

            if (Field.PassesFilter(plana::core::FieldFilter::Saved)) {
                CHECK_FALSE(Field.Name.ends_with("EntityName"));
                CHECK_FALSE(Field.Name.ends_with("EntityUuid"));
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
