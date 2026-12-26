#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "ThirdPersonSampleSession.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/gameplay/GameModule.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr std::string_view TransformName = "Transform";

constexpr std::array<std::string_view, 3> PerEntityOwned{TransformName, "Projection", "Camera"};

[[nodiscard]] bool IsPerEntityOwned(std::string_view Component) {
    return std::ranges::find(PerEntityOwned, Component) != PerEntityOwned.end();
}

[[nodiscard]] bool IsGameSystem(const runtime::Runtime& Engine, std::string_view Name) {
    const gameplay::IGameModule* Game = Engine.TryGetGameModule();
    return Game != nullptr && Name.starts_with(std::string(Game->GetName()) + '.');
}

[[nodiscard]] std::string ModuleOf(std::string_view SystemName) {
    return std::string(SystemName.substr(0, SystemName.find('.')));
}

[[nodiscard]] std::set<u64> EntitiesMovedByPhysics(const world::World& WorldRef) {
    std::set<u64> Moved;
    WorldRef.Each<world::TransformComponent>([&](world::EntityId Entity,
                                                 const world::TransformComponent& /*Transform*/) {
        if (physics::TransformMovedByPhysics(WorldRef, Entity)) {
            Moved.insert(Entity.Pack64());
        }
    });
    return Moved;
}

// Text, lists and objects keep their values outside the component, so they can change while its bytes stay the same.
[[nodiscard]] bool MayChangeElsewhere(const core::FieldDescriptor& Field) {
    return Field.Kind == core::FieldKind::String || Field.Kind == core::FieldKind::Array ||
        Field.Kind == core::FieldKind::Object;
}

struct FieldChange {
    const world::IComponentPool* Pool = nullptr;
    u64 Entity = 0;
    std::shared_ptr<const core::Json> Before;
    std::shared_ptr<const core::Json> After;
};

// Finds the components whose fields changed since the last read. While the bytes of a component stay the same, it reads
// only the fields that can change without them: JSON of the whole world around every system takes minutes.
class ComponentWatcher final {
public:
    [[nodiscard]] std::vector<FieldChange> ReadChanges(const world::World& WorldRef) {
        std::vector<FieldChange> Changes;
        ++ReadNumber;
        for (const core::TypeDescriptor* Descriptor : WorldRef.GetRegisteredComponents()) {
            const world::IComponentPool* Pool = WorldRef.FindPoolByName(Descriptor->Name);
            if (Pool == nullptr || Pool->HasWriteOwner()) {
                continue;
            }
            std::unordered_map<u64, LastRead>& PoolReads = LastReads[Descriptor->Name];
            for (const world::EntityId Entity : Pool->GetDenseEntities()) {
                const void* Component = Pool->GetRaw(Entity);
                const std::span Bytes(static_cast<const std::byte*>(Component), Descriptor->SizeBytes);
                LastRead& Last = PoolReads[Entity.Pack64()];
                const bool WasThere = Last.ReadNumber + 1u == ReadNumber;
                Last.ReadNumber = ReadNumber;
                if (WasThere && std::memcmp(Last.Bytes.data(), Component, Descriptor->SizeBytes) == 0 &&
                    std::ranges::none_of(Descriptor->Fields, [&](const core::FieldDescriptor& Field) {
                        return MayChangeElsewhere(Field) &&
                            Field.ReadJson(Component, core::FieldFilter::All) != (*Last.Fields)[Field.JsonKey];
                    })) {
                    continue;
                }
                Last.Bytes.assign(Bytes.begin(), Bytes.end());
                auto Fields = std::make_shared<const core::Json>(
                    test::ValueOf(Pool->SerializeEntityJson(Entity, core::FieldFilter::All))
                );
                if (WasThere && *Fields != *Last.Fields) {
                    Changes.push_back(
                        FieldChange{.Pool = Pool, .Entity = Entity.Pack64(), .Before = Last.Fields, .After = Fields}
                    );
                }
                Last.Fields = std::move(Fields);
            }
        }
        return Changes;
    }

private:
    struct LastRead {
        u64 ReadNumber = 0;
        std::vector<std::byte> Bytes;
        std::shared_ptr<const core::Json> Fields;
    };

    std::map<std::string, std::unordered_map<u64, LastRead>> LastReads;
    u64 ReadNumber = 1;
};

class EngineWriteRecorder final {
public:
    explicit EngineWriteRecorder(runtime::Runtime& InEngine)
        : Engine(InEngine) {
        Engine.GetSystemScheduler().SetRunObserver([this](const world::SystemDescription& System, bool Finished) {
            Observe(System, Finished);
        });
    }
    ~EngineWriteRecorder() {
        Engine.GetSystemScheduler().SetRunObserver({});
    }
    EngineWriteRecorder(const EngineWriteRecorder&) = delete;
    EngineWriteRecorder& operator=(const EngineWriteRecorder&) = delete;
    EngineWriteRecorder(EngineWriteRecorder&&) = delete;
    EngineWriteRecorder& operator=(EngineWriteRecorder&&) = delete;

    std::map<std::string, std::set<std::string>> Written;
    std::map<std::pair<std::string, u64>, std::set<std::string>> EntityWriters;
    std::set<std::string> PhysicsOwnerProblems;

    [[nodiscard]] std::string DescribeEntity(u64 Packed) const {
        const world::World& WorldRef = Engine.GetWorld();
        const world::EntityId Entity = world::EntityId::Unpack64(Packed);
        const auto* Name = WorldRef.IsAlive(Entity) ? WorldRef.TryGet<world::NameComponent>(Entity) : nullptr;
        return Name != nullptr ? "'" + Name->Name + "'" : "entity " + std::to_string(Packed);
    }

private:
    void Observe(const world::SystemDescription& System, bool Finished) {
        const world::World& WorldRef = Engine.GetWorld();
        const std::vector<FieldChange> Changes = Watcher.ReadChanges(WorldRef);
        if (!Finished) {
            MovedBefore = EntitiesMovedByPhysics(WorldRef);
            return;
        }
        const std::set<u64> MovedAfter = EntitiesMovedByPhysics(WorldRef);
        const bool EngineSystem = !IsGameSystem(Engine, System.Name);
        for (const FieldChange& Change : Changes) {
            const core::TypeDescriptor& Type = Change.Pool->GetTypeDescriptor();
            if (Type.Name == TransformName) {
                ObserveTransformWrite(
                    System.Name,
                    Change.Entity,
                    MovedBefore.contains(Change.Entity) || MovedAfter.contains(Change.Entity)
                );
            } else if (IsPerEntityOwned(Type.Name)) {
                EntityWriters[{Type.Name, Change.Entity}].insert(ModuleOf(System.Name));
            }
            if (!EngineSystem || IsPerEntityOwned(Type.Name)) {
                continue;
            }
            for (const core::FieldDescriptor& Field : Type.Fields) {
                if ((*Change.After)[Field.JsonKey] != (*Change.Before)[Field.JsonKey]) {
                    Written[Type.Name + "." + Field.CppName].insert(System.Name);
                }
            }
        }
    }

    void ObserveTransformWrite(const std::string& SystemName, u64 Entity, bool MovedByPhysics) {
        const std::string Module = ModuleOf(SystemName);
        if (MovedByPhysics && Module != "physics") {
            PhysicsOwnerProblems.insert(
                SystemName + " wrote the Transform of " + DescribeEntity(Entity) +
                ", which physics moves (send physics::TeleportRequest)"
            );
        } else if (!MovedByPhysics && Module == "physics") {
            PhysicsOwnerProblems.insert(
                SystemName + " wrote the Transform of " + DescribeEntity(Entity) + ", which physics does not move"
            );
        } else if (!MovedByPhysics) {
            EntityWriters[{std::string(TransformName), Entity}].insert(Module);
        }
    }

    runtime::Runtime& Engine;
    ComponentWatcher Watcher;
    std::set<u64> MovedBefore;
};

void RequireNoEngineWritesToGameComponents(const EngineWriteRecorder& Recorder) {
    std::ostringstream Unlisted;
    for (const auto& [Field, Systems] : Recorder.Written) {
        Unlisted << Field << " (written by";
        for (const std::string& System : Systems) {
            Unlisted << ' ' << System;
        }
        Unlisted << ")\n";
    }
    INFO(
        "Engine systems wrote these fields of components no module owns. Move them into the module's "
        "<Name>RuntimeComponent (AGENTS.md rule `write-owner`) and let others send it a request:\n"
        << Unlisted.str()
    );
    CHECK(Unlisted.str().empty());
}

void RequireOneOwnerPerEntity(const EngineWriteRecorder& Recorder) {
    std::ostringstream Problems;
    for (const std::string& Problem : Recorder.PhysicsOwnerProblems) {
        Problems << Problem << '\n';
    }
    for (const auto& [Key, Modules] : Recorder.EntityWriters) {
        if (Modules.size() < 2u) {
            continue;
        }
        Problems << Key.first << " of " << Recorder.DescribeEntity(Key.second) << " written by modules";
        for (const std::string& Module : Modules) {
            Problems << ' ' << Module;
        }
        Problems << '\n';
    }
    INFO(
        "Every entity's Transform, Projection and Camera have one owner (AGENTS.md rule `write-owner`): physics for "
        "the Transform of what it moves, otherwise the one module that drives the entity; others send that owner a "
        "request:\n"
        << Problems.str()
    );
    CHECK(Problems.str().empty());
}

}  // namespace

TEST_CASE(
    "Engine systems write only their own runtime components (third-person sample)",
    "[runtime][write-owner][slow]"
) {
    test::ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Initialized);
    const EngineWriteRecorder Recorder(Session.Engine);

    for (i32 Tick = 0; Tick < 150; ++Tick) {
        platform::InputFrame Frame{};
        Frame.InjectedMove = core::Vec2{0.3f, 1.0f};
        Frame.LookDelta = (Tick % 3 == 0) ? core::Vec2{2.0f, 0.5f} : core::Vec2{0.0f, 0.0f};
        Frame.SetKeyDown(platform::KeyCode::LeftShift, Tick >= 30 && Tick < 60);
        Frame.SetKeyDown(platform::KeyCode::Space, Tick == 70);
        Frame.SetKeyDown(platform::KeyCode::LeftControl, Tick >= 100 && Tick < 130);
        Session.Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Session.Engine.StepFrame());
    }
    RequireNoEngineWritesToGameComponents(Recorder);
    RequireOneOwnerPerEntity(Recorder);
}

TEST_CASE("Engine systems write only their own runtime components (showcase)", "[runtime][write-owner]") {
    runtime::Runtime Engine;
    runtime::RuntimeConfig Config = test::InTestGame(
        test::MakeHeadlessConfig("plana-write-owner-audit", "game://scenes/humanoid_showcase.scene.json")
    );
    Config.WorkerThreads = 2;
    REQUIRE(Engine.Initialize(Config));
    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Heroine = WorldRef.FindEntityByName("VrmHeroine");
    REQUIRE(Heroine.IsValid());
    const EngineWriteRecorder Recorder(Engine);

    for (i32 Tick = 0; Tick < 150; ++Tick) {
        if (Tick == 40) {
            WorldRef.SendRequest(
                physics::RagdollActivateRequest{
                    .Target = WorldRef.MakeRef(Heroine),
                    .ImpulseNs = core::Vec3{0.0f, 200.0f, 400.0f}
                }
            );
        }
        platform::InputFrame Frame{};
        Frame.InjectedMove = core::Vec2{0.0f, 1.0f};
        Frame.LookDelta = core::Vec2{1.0f, 0.0f};
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrame());
    }
    RequireNoEngineWritesToGameComponents(Recorder);
    RequireOneOwnerPerEntity(Recorder);
    Engine.Shutdown();
}
