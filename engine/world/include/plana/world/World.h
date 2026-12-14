#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/EngineService.h"
#include "plana/world/Entity.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"
#include "plana/world/Message.h"
#include "plana/world/Prefab.h"
#include "plana/world/SystemWorldFwd.h"
#include "plana/world/TuningResource.h"

namespace plana::world {

class World;

// Structural changes a system asks for while the world may be iterating (Bevy `Commands`, Unity
// `EntityCommandBuffer`). They wait here until the next sync point, World::ApplyCommands, which applies them in
// ascending EntityId order.
class Commands {
public:
    explicit Commands(World& InOwner) noexcept
        : Owner(&InOwner) {}

    // Spawns a prefab instance at the next sync point; the root's Uuid is taken now from the seeded sequence, so the
    // returned EntityRef resolves once the instance is in (and is the same in a replay). Game code names Prefab with
    // the generated plana/games/<game>/Prefabs.h. A prefab that fails its checks spawns nothing and logs why.
    EntityRef SpawnPrefab(const core::PrefabPath& Prefab, PrefabSpawnOptions Options = {});
    // Despawns Entity and its descendants at the next sync point; an entity already gone by then is skipped.
    void Despawn(EntityId Entity) {
        if (Entity.IsValid()) {
            PendingDespawns.push_back(Entity);
        }
    }
    // Puts Value on Entity (replacing the one it holds) or takes ComponentType off it at the next sync point, after the
    // queued prefab spawns and before the despawns. All of an entity's queued edits apply together and must keep the
    // component rules (World::FindComponentRuleErrors: Requires, ConflictsWith); otherwise none applies, which is
    // logged and fails an assert in builds with asserts. A game component with engine state (a `<Name>Runtime` whose
    // RuntimeOf names it) gets that state added or removed with it. An entity gone by then is skipped.
    // Engine state (an OwnedComponent) and authoring-only components cannot be queued.
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType> && !AuthoringOnlyComponent<ComponentType>)
    void Insert(EntityId Entity, ComponentType Value) {
        if (Entity.IsValid()) {
            PendingComponentEdits.push_back(
                PendingComponentEdit{
                    .Entity = Entity,
                    .Type = &ComponentType::DescribeType(),
                    .Adds = true,
                    .Apply = [Entity, Stored = std::move(Value)](auto& Target) {
                        (void)Target.template AddOrReplaceComponent<ComponentType>(Entity, Stored);
                    },
                }
            );
        }
    }
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType> && !AuthoringOnlyComponent<ComponentType>)
    void Remove(EntityId Entity) {
        if (Entity.IsValid()) {
            PendingComponentEdits.push_back(
                PendingComponentEdit{
                    .Entity = Entity,
                    .Type = &ComponentType::DescribeType(),
                    .Adds = false,
                    .Apply = [Entity](auto& Target) {
                        (void)Target.template RemoveComponent<ComponentType>(Entity);
                    },
                }
            );
        }
    }

private:
    friend class World;

    // One queued Insert or Remove.
    struct PendingComponentEdit {
        EntityId Entity{};
        const core::TypeDescriptor* Type = nullptr;
        // Insert (true) or Remove (false).
        bool Adds = true;
        std::function<void(World&)> Apply;
    };

    World* Owner = nullptr;
    std::vector<PendingPrefabSpawn> PendingPrefabSpawns;
    std::vector<PendingComponentEdit> PendingComponentEdits;
    std::vector<EntityId> PendingDespawns;
};

// Instance-owned pragmatic hybrid ECS registry (zero global singletons).
// Supports multiple simultaneous worlds in a single process for multi-instance netcode and tests.
class World {
public:
    explicit World(u64 InDeterministicSeed = 0x504C414E415F5732ULL);
    ~World() noexcept;

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void SetDeterministicSeed(u64 InSeed) noexcept;
    [[nodiscard]] u64 GetDeterministicSeed() const noexcept {
        return DeterministicSeed;
    }

    // Separates the seeded Uuid sequences of worlds that share a seed: 0 = the authoritative world (single player,
    // server), a peer number for a client's own predicted spawns. Namespace 0 gives the same Uuids as no namespace.
    void SetUuidNamespace(u32 Namespace) noexcept {
        UuidNamespace = Namespace;
    }
    // How many seeded Uuids were handed out since the last Clear(). It is simulation state: a tick snapshot or save
    // that restores entities must restore it too, so the next spawn gets the same Uuid as in the original run.
    [[nodiscard]] u64 GetUuidCounter() const noexcept {
        return NextUuidCounter;
    }
    // Puts the counter back to a saved one (a save game load); only the runtime holds the key.
    void SetUuidCounter(const runtime::RuntimeWriteKey& /*Key*/, u64 Counter) noexcept {
        NextUuidCounter = Counter;
    }

    void SetSceneName(std::string_view Name) {
        SceneName = std::string(Name);
    }
    [[nodiscard]] const std::string& GetSceneName() const noexcept {
        return SceneName;
    }

    // Optional scene header metadata naming the game (IGameModule::GetName(), e.g. "first_person_sample") whose game
    // rules the scene's interactions rely on. Empty = engine-only scene. The world only stores the string; the runtime
    // compares it against the attached module and reports mismatches.
    void SetRequiredGameModule(std::string_view ModuleName) {
        RequiredGameModule = std::string(ModuleName);
    }
    [[nodiscard]] const std::string& GetRequiredGameModule() const noexcept {
        return RequiredGameModule;
    }

    // --- Entity Lifecycle ---
    // Entity created by the running game: its Uuid is the next one of the seeded sequence
    // FromSeed(seed mixed with the Uuid namespace, counter), so a replay with the same seed gets the same Uuids.
    [[nodiscard]] EntityId Spawn(std::string_view Name = {});
    // Entity with a Uuid chosen by the caller (scene file, undo, agent edit). Returns an invalid EntityId and changes
    // nothing when Id is zero or an alive entity already has it: two entities never share a Uuid, and an existing
    // entity is never reused by accident.
    [[nodiscard]] EntityId SpawnWithUuid(std::string_view Name, core::Uuid Id);
    // SpawnWithUuid for an entity the runtime makes while the game runs (a joining player's Player): it is marked
    // RuntimeSpawnedComponent, so scene saves leave it out. Only the runtime holds the key; game code spawns with
    // Commands, whose prefab instances are marked the same way.
    [[nodiscard]] EntityId SpawnAtRuntime(const runtime::RuntimeWriteKey& Key, std::string_view Name, core::Uuid Id);
    // True when the running game made Entity (RuntimeSpawnedComponent), so no scene file holds it.
    [[nodiscard]] bool IsSpawnedAtRuntime(EntityId Entity) const noexcept;
    // Destroys Entity and every descendant (each entity whose ChildOf chain leads to it), like
    // Bevy's recursive despawn, so no child is left with a missing parent. Returns false when Entity is not alive.
    [[nodiscard]] bool Despawn(EntityId Entity);
    // Entity followed by its descendants (children, then grandchildren, ...; ascending EntityId within each level).
    // Empty when Entity is not alive. These are the entities Despawn(Entity) removes.
    [[nodiscard]] std::vector<EntityId> CollectWithDescendants(EntityId Entity) const;
    void Clear();

    [[nodiscard]] bool IsAlive(EntityId Entity) const noexcept;
    [[nodiscard]] usize GetAliveEntityCount() const noexcept {
        return AliveCount;
    }

    [[nodiscard]] core::Uuid GetUuid(EntityId Entity) const noexcept;
    [[nodiscard]] EntityId FindEntityByUuid(const core::Uuid& Id) const noexcept;
    [[nodiscard]] EntityId FindEntityByName(std::string_view Name) const noexcept;

    // EntityRef links (see EntityRef.h): MakeRef captures an entity's Uuid; Resolve returns the linked alive entity
    // (invalid when unset or gone), using the cache when it still matches. The non-const overload also refreshes
    // the cache.
    [[nodiscard]] EntityRef MakeRef(EntityId Entity) const noexcept;
    [[nodiscard]] EntityId Resolve(const EntityRef& Ref) const noexcept;
    EntityId Resolve(EntityRef& Ref) const noexcept;

    // The entities whose ChildOf names Entity as their parent, in the order they were attached (one whose parent
    // changed goes last under the new parent). Valid until the next ChildOf change.
    [[nodiscard]] std::span<const EntityId> ChildrenOf(EntityId Entity) const noexcept;

    // Returns all alive entities sorted in ascending EntityId order for deterministic processing.
    [[nodiscard]] std::vector<EntityId> GetAliveEntitiesSorted() const;

    // The deferred structural changes systems queue (see Commands). ApplyCommands is the sync point that applies them;
    // Runtime calls it after each fixed-tick stage.
    [[nodiscard]] Commands& GetCommands() noexcept {
        return PendingCommands;
    }
    // Applies queued prefab spawns (in queue order), then component inserts and removals, then despawns. Its component
    // writes belong to the sync point, not to the system that calls it, so the access recorder does not see them.
    void ApplyCommands();
    // Prefab files this world spawns from (Commands::SpawnPrefab).
    [[nodiscard]] PrefabLibrary& GetPrefabs() noexcept {
        return Prefabs;
    }
    [[nodiscard]] const PrefabLibrary& GetPrefabs() const noexcept {
        return Prefabs;
    }

    // --- Typed Component Access ---
    template <ReflectableComponent ComponentType>
    ComponentPool<ComponentType>& RegisterComponent(
        const core::TypeDescriptor& Descriptor = ComponentType::DescribeType()
    ) {
        const std::type_index Key(typeid(ComponentType));
        if (const auto Found = PoolsByType.find(Key); Found != PoolsByType.end()) {
            return *static_cast<ComponentPool<ComponentType>*>(Pools[Found->second].get());
        }

        PLANA_ASSERT(
            !PoolsByName.contains(Descriptor.Name),
            "Duplicate component descriptor name registered under a different C++ type"
        );
        // Every `<Name>Runtime` declares the game component it follows, and only those do (AGENTS.md rule
        // `write-owner`).
        PLANA_ASSERT(
            Descriptor.Name.ends_with("Runtime") == RuntimeComponent<ComponentType>,
            "component '{}': a name ending in Runtime and `using RuntimeOf = <Name>Component;` go together",
            Descriptor.Name
        );
        // Only engine results own a WriteKey: a `<Name>Runtime` or a world-space `Global<Name>`.
        PLANA_ASSERT(
            !OwnedComponent<ComponentType> || RuntimeComponent<ComponentType> || Descriptor.Name.starts_with("Global"),
            "component '{}' has a WriteKey, which only a <Name>Runtime or Global<Name> component has",
            Descriptor.Name
        );

        usize InputPool = 0;
        if constexpr (RuntimeComponent<ComponentType>) {
            using InputType = typename ComponentType::RuntimeOf;
            (void)RegisterComponent<InputType>();
            InputPool = PoolsByType.at(std::type_index(typeid(InputType)));
        }
        auto PoolPtr = std::make_unique<ComponentPool<ComponentType>>(Descriptor);
        auto* RawPtr = PoolPtr.get();
        const usize PoolIndex = Pools.size();
        Pools.push_back(std::move(PoolPtr));
        PoolsByType.emplace(Key, PoolIndex);
        PoolsByName.emplace(Descriptor.Name, PoolIndex);
        RuntimeFollowers.emplace_back();
        if constexpr (RuntimeComponent<ComponentType>) {
            AddRuntimeFollower(InputPool, PoolIndex);
        }
        return *RawPtr;
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] ComponentPool<ComponentType>* FindPool() noexcept {
        const auto Found = PoolsByType.find(std::type_index(typeid(ComponentType)));
        if (Found == PoolsByType.end()) {
            return nullptr;
        }
        return static_cast<ComponentPool<ComponentType>*>(Pools[Found->second].get());
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] const ComponentPool<ComponentType>* FindPool() const noexcept {
        const auto Found = PoolsByType.find(std::type_index(typeid(ComponentType)));
        if (Found == PoolsByType.end()) {
            return nullptr;
        }
        return static_cast<const ComponentPool<ComponentType>*>(Pools[Found->second].get());
    }

    // Writable access (AddOrReplace, GetOrAdd, non-const TryGet, Remove, non-const Each) to an
    // OwnedComponent takes its owner's WriteKey first; without it a non-const TryGet falls back to the const one. An
    // IndexedComponent (ChildOf) is only replaced or removed: AddOrReplace returns it const, TryGet, Get and Each give
    // it const, and it has no GetOrAdd.
    template <ReflectableComponent ComponentType, typename... Args>
        requires(!OwnedComponent<ComponentType>)
    decltype(auto) AddOrReplace(EntityId Entity, Args&&... InArgs) {
        return AddOrReplaceComponent<ComponentType>(Entity, std::forward<Args>(InArgs)...);
    }
    template <ReflectableComponent ComponentType, typename... Args>
        requires OwnedComponent<ComponentType>
    ComponentType& AddOrReplace(const typename ComponentType::WriteKey& /*Key*/, EntityId Entity, Args&&... InArgs) {
        return AddOrReplaceComponent<ComponentType>(Entity, std::forward<Args>(InArgs)...);
    }
    // Deleted: engine state one module owns (a *RuntimeComponent) is written only by that module with its WriteKey;
    // other code reads it and sends the module a request (AGENTS.md rule `write-owner`).
    template <ReflectableComponent ComponentType, typename... Args>
        requires OwnedComponent<ComponentType>
    ComponentType& AddOrReplace(EntityId Entity, Args&&... InArgs) = delete;

    // The entity's component, added with default values first when it has none (an existing one is kept as is).
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType> && !IndexedComponent<ComponentType>)
    ComponentType& GetOrAdd(EntityId Entity) {
        return GetOrAddComponent<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    ComponentType& GetOrAdd(const typename ComponentType::WriteKey& /*Key*/, EntityId Entity) {
        return GetOrAddComponent<ComponentType>(Entity);
    }
    // Deleted: only the owner module, with its WriteKey (AGENTS.md rule `write-owner`).
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    ComponentType& GetOrAdd(EntityId Entity) = delete;

    template <ReflectableComponent ComponentType>
    [[nodiscard]] bool Has(EntityId Entity) const noexcept {
        const auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr && Pool->Contains(Entity);
    }

    // nullptr when the entity is invalid, destroyed (stale generation) or has no such component, so callers need no
    // IsValid()/IsAlive() check first.
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType> && !IndexedComponent<ComponentType>)
    [[nodiscard]] ComponentType* TryGet(EntityId Entity) noexcept {
        return TryGetMutable<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    [[nodiscard]] ComponentType* TryGet(const typename ComponentType::WriteKey& /*Key*/, EntityId Entity) noexcept {
        return TryGetMutable<ComponentType>(Entity);
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] const ComponentType* TryGet(EntityId Entity) const noexcept {
        const auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr ? Pool->TryGet(Entity) : nullptr;
    }

    // The entity's component where it must be there (Bevy Query::get(..).unwrap()): a missing one fails PLANA_VERIFY.
    // TryGet where it may be missing.
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType> && !IndexedComponent<ComponentType>)
    [[nodiscard]] ComponentType& Get(EntityId Entity) noexcept {
        auto* const Found = TryGetMutable<ComponentType>(Entity);
        PLANA_VERIFY(Found != nullptr, "entity has no {}", ComponentType::DescribeType().Name);
        return *Found;
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    [[nodiscard]] ComponentType& Get(const typename ComponentType::WriteKey& Key, EntityId Entity) noexcept {
        auto* const Found = TryGet<ComponentType>(Key, Entity);
        PLANA_VERIFY(Found != nullptr, "entity has no {}", ComponentType::DescribeType().Name);
        return *Found;
    }
    template <ReflectableComponent ComponentType>
    [[nodiscard]] const ComponentType& Get(EntityId Entity) const noexcept {
        const auto* const Found = TryGet<ComponentType>(Entity);
        PLANA_VERIFY(Found != nullptr, "entity has no {}", ComponentType::DescribeType().Name);
        return *Found;
    }

    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType>)
    [[nodiscard]] bool Remove(EntityId Entity) {
        return RemoveComponent<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    [[nodiscard]] bool Remove(const typename ComponentType::WriteKey& /*Key*/, EntityId Entity) {
        return RemoveComponent<ComponentType>(Entity);
    }
    // Deleted: only the owner module, with its WriteKey (AGENTS.md rule `write-owner`).
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    [[nodiscard]] bool Remove(EntityId Entity) = delete;

    // Engine state follows its game component (AGENTS.md rule `write-owner`): adding RuntimeType::RuntimeOf to an
    // entity, by any path (AddOrReplace, Commands, scene loads, prefab spawns, agent patches), adds a RuntimeType with
    // default values, and removing it removes the RuntimeType (MatchRuntimeFollowers).
    // The writable RuntimeType of an entity holding RuntimeType::RuntimeOf, or nullptr without it. The pointer is valid
    // until the next add or remove of a RuntimeType.
    template <ReflectableComponent RuntimeType>
        requires RuntimeComponent<RuntimeType>
    [[nodiscard]] RuntimeType* RuntimeOf(const typename RuntimeType::WriteKey& /*Key*/, EntityId Entity) {
        return RuntimeOfMutable<RuntimeType>(Entity);
    }

    // --- Resources ---
    // One value per C++ type per World for world-wide data that is not per-entity (time/step info,
    // input snapshot, non-owning service views). Resources survive Clear() and scene loads; setting an
    // existing resource assigns in place so earlier references stay valid.
    template <std::movable ResourceType>
        requires(!EngineService<ResourceType>)
    ResourceType& SetResource(ResourceType Value) {
        const std::type_index Key(typeid(ResourceType));
        if (const auto Found = Resources.find(Key); Found != Resources.end()) {
            auto* Existing = static_cast<ResourceType*>(Found->second.get());
            *Existing = std::move(Value);
            return *Existing;
        }
        auto Holder = std::make_shared<ResourceType>(std::move(Value));
        ResourceType& Stored = *Holder;
        Resources.emplace(Key, std::move(Holder));
        return Stored;
    }

    // An engine service (plana/world/EngineService.h) the caller owns: the World keeps only its address, so a system
    // that declares it reaches it through its view (GetResource). The owner removes it (RemoveResource) before it dies.
    template <EngineService ServiceType>
    void SetService(ServiceType& Service) {
        Resources.insert_or_assign(
            std::type_index(typeid(ServiceType)),
            std::shared_ptr<void>(std::shared_ptr<void>{}, static_cast<void*>(&Service))
        );
    }

    template <typename ResourceType>
    [[nodiscard]] ResourceType* TryGetResource() noexcept {
        const auto Found = Resources.find(std::type_index(typeid(ResourceType)));
        return Found == Resources.end() ? nullptr : static_cast<ResourceType*>(Found->second.get());
    }

    template <typename ResourceType>
    [[nodiscard]] const ResourceType* TryGetResource() const noexcept {
        const auto Found = Resources.find(std::type_index(typeid(ResourceType)));
        return Found == Resources.end() ? nullptr : static_cast<const ResourceType*>(Found->second.get());
    }

    template <typename ResourceType>
    [[nodiscard]] bool HasResource() const noexcept {
        return Resources.contains(std::type_index(typeid(ResourceType)));
    }

    template <typename ResourceType>
    [[nodiscard]] bool RemoveResource() {
        return Resources.erase(std::type_index(typeid(ResourceType))) > 0;
    }

    // --- Game resources ---
    // Game-wide simulation state (plana/world/GameResource.h). The game module registers each type once, in
    // IGameModule::OnRegisterComponents (gameplay::GameComponentRegistrar); registering it again only puts it back to
    // its default. Unlike the engine resources above, Clear() (scene load) resets it to its default like entities.
    template <GameResource ResourceType>
    void RegisterGameResource() {
        const core::TypeDescriptor& Descriptor = ResourceType::DescribeType();
        PLANA_ASSERT(
            Descriptor.Name == std::string_view(ResourceType::ResourceName),
            "a game resource's ResourceName and reflected type name must be the same string"
        );
        SetResource(ResourceType{});
        const std::type_index Key(typeid(ResourceType));
        for (const GameResourceSlot& Slot : GameResources) {
            PLANA_ASSERT(
                Slot.Type == Key || Slot.Descriptor->Name != Descriptor.Name,
                "two game resources share one name"
            );
            if (Slot.Type == Key) {
                return;
            }
        }
        GameResources.push_back(
            GameResourceSlot{
                .Type = Key,
                .Descriptor = &Descriptor,
                .Find = [](const World& Source) -> const void* {
                    return Source.TryGetResource<ResourceType>();
                },
                .Reset =
                    [](World& Target) {
                        Target.SetResource(ResourceType{});
                    },
                .Read = [](const core::Json& Fields) -> core::Result<GameResourceSetter> {
                    ResourceType Value{};
                    if (core::Result<void> Patched =
                            ResourceType::DescribeType().PatchFromJson(&Value, Fields, core::FieldFlags::Serializable);
                        !Patched) {
                        return core::Fail(std::move(Patched).error());
                    }
                    return GameResourceSetter([Value = std::move(Value)](World& Target) {
                        Target.SetResource(Value);
                    });
                },
            }
        );
    }

    template <typename ResourceType>
    [[nodiscard]] bool IsGameResource() const noexcept {
        const std::type_index Key(typeid(ResourceType));
        return std::ranges::any_of(GameResources, [&Key](const GameResourceSlot& Slot) {
            return Slot.Type == Key;
        });
    }

    // Registered game resources in registration order.
    [[nodiscard]] std::span<const GameResourceSlot> GetGameResources() const noexcept {
        return GameResources;
    }

    // --- Tuning resources ---
    // Game-wide values (plana/world/TuningResource.h). Each engine module registers its own once, next to its
    // components (a game module's: RegisterGameTuning); registering again keeps the values. They survive Clear() and
    // scene loads.
    template <TuningResource TuningType>
    void RegisterTuning() {
        AddTuning<TuningType>(false);
    }
    // A game module's tuning resource (gameplay::GameComponentRegistrar::RegisterTuning): its file is
    // game://config/<TuningName>.json.
    template <TuningResource TuningType>
    void RegisterGameTuning() {
        AddTuning<TuningType>(true);
    }

    // Registered tuning resources in registration order.
    [[nodiscard]] std::span<const TuningSlot> GetTunings() const noexcept {
        return Tunings;
    }
    [[nodiscard]] const TuningSlot* FindTuning(std::string_view Name) const noexcept;

    // The values of a registered tuning resource (code outside systems: inspection, capture metadata, DevTools).
    template <TuningResource TuningType>
    [[nodiscard]] const TuningType& GetTuning() const {
        const auto* const Found = TryGetResource<TuningType>();
        PLANA_VERIFY(Found != nullptr, "tuning '{}' is not registered in this World", TuningType::TuningName);
        return *Found;
    }

    // Raised by every write of the tuning resource, so a reader that caches derived data rebuilds it on a change.
    template <TuningResource TuningType>
    [[nodiscard]] u64 GetResourceRevision() const noexcept {
        const TuningSlot* const Slot = FindTuning(TuningType::TuningName);
        return Slot != nullptr ? Slot->Revision : 0u;
    }

    // The one way tuning values change: the fields Values names, written over the current values (PatchTuning) or over
    // the code defaults (ReplaceTuning: a whole config file), all or nothing. While the engine runs, call them through
    // runtime::Runtime::PatchTuning / ReplaceTuning, never from systems.
    [[nodiscard]] core::Result<void> PatchTuning(std::string_view Name, const core::Json& Values);
    [[nodiscard]] core::Result<void> ReplaceTuning(std::string_view Name, const core::Json& Values);
    // The values as JSON (field keys), filtered by RequiredFlag; null for an unknown name.
    [[nodiscard]] core::Json TuningToJson(
        std::string_view Name,
        core::FieldFlags RequiredFlag = core::FieldFlags::Serializable
    ) const;

    // {"<ResourceName>": {fields...}} for every registered game resource, the fields filtered by RequiredFlag
    // (Inspect, fingerprints).
    [[nodiscard]] core::Json SerializeGameResources(
        core::FieldFlags RequiredFlag = core::FieldFlags::Inspectable
    ) const;
    // Reads {"<ResourceName>": {fields...}} (SerializeGameResources with FieldFlags::Serializable, a save) without
    // changing this World: every named resource must be registered and its fields valid, all or nothing. The setters
    // put the values in; a registered resource the JSON leaves out keeps the value it has then.
    [[nodiscard]] core::Result<std::vector<GameResourceSetter>> ReadGameResources(const core::Json& Values) const;

    // --- Requests ---
    // One-shot commands sent to an engine system as data (ARCHITECTURE.md 3.5 "게임 → 엔진 명령"): play an effect
    // once, burst an emitter, start a roll. Every request type is reflected (static DescribeType, entity targets as
    // EntityRef) so agents and DevTools send the same requests by name (SendRequestJson). Requests and messages share
    // one queue type (EventQueue). One system takes each request type (its view's Takes<>; SystemScheduler::Build
    // refuses a second), and the scheduler runs that stage's senders (Sends<>) before it, so it takes a request in the
    // tick it was sent; one sent later (a later stage, outside the tick) waits for the next tick, and one still untaken
    // after that is dropped and logged when the fixed tick ends (EndRequestTick; paused ticks do not count), so no
    // request goes stale. Lasting state (an emitter that keeps emitting) is a component field instead. Clear() drops
    // pending requests.

    // Makes the type sendable by name before anything sent or took it; the consuming module calls it where it
    // registers its components.
    template <ReflectableRequest RequestType>
    void RegisterRequest() {
        (void)GetEventQueue<RequestType>();
    }

    template <ReflectableRequest RequestType>
    void SendRequest(RequestType Request) {
        GetEventQueue<RequestType>().Entries.push_back(std::move(Request));
    }

    // Every pending request of this type in the order sent; the queue is empty afterwards.
    template <ReflectableRequest RequestType>
    [[nodiscard]] std::vector<RequestType> TakeRequests() {
        EventQueue<RequestType>& Queue = GetEventQueue<RequestType>();
        Queue.CarriedCount = 0;
        return std::exchange(Queue.Entries, {});
    }

    // Sends a registered request type from its reflected JSON fields (agents, DevTools); an unknown type name is
    // NotFound, a field the type rejects InvalidData.
    [[nodiscard]] core::Result<void> SendRequestJson(std::string_view TypeName, const core::Json& Fields);

    // Descriptors of every registered request type, sorted by name.
    [[nodiscard]] std::vector<const core::TypeDescriptor*> GetRequestTypes() const;

    struct UntakenRequests {
        std::string TypeName;
        usize Count = 0;
    };
    // Ends a fixed tick: drops the requests that were already pending at the previous tick end (no consumer took them
    // for a whole tick) and returns them per type, sorted by name. Requests sent this tick stay for the next one.
    [[nodiscard]] std::vector<UntakenRequests> EndRequestTick();

    // --- Messages ---
    // Things that happened this fixed tick, for any number of later systems (plana/world/Message.h). The writing
    // system declares the type in Writes, readers in Reads; the scheduler runs readers after writers.

    // Makes the type readable and writable by name (agents); the writing module calls it where it registers its
    // components, before anything writes the type.
    template <ReflectableMessage MessageType>
    void RegisterMessage() {
        (void)GetEventQueue<MessageType>();
    }

    template <ReflectableMessage MessageType>
    void WriteMessage(MessageType Message) {
        PLANA_ASSERT(
            EventQueues.contains(std::type_index(typeid(MessageType))),
            "a message type is written before it is registered: its module calls World::RegisterMessage, a game "
            "GameComponentRegistrar::RegisterGameMessage"
        );
        GetEventQueue<MessageType>().Entries.push_back(std::move(Message));
    }

    // Messages of this type written so far this tick, in the order written.
    template <ReflectableMessage MessageType>
    [[nodiscard]] std::span<const MessageType> ReadMessages() const {
        const auto Found = EventQueues.find(std::type_index(typeid(MessageType)));
        if (Found == EventQueues.end()) {
            return {};
        }
        return static_cast<const EventQueue<MessageType>&>(*Found->second).Entries;
    }

    // The messages of a registered type, as ReadMessages gives them, each as its reflected JSON fields (agents read
    // the messages of the last tick between frames). NotFound for an unknown type name.
    [[nodiscard]] core::Result<core::Json> ReadMessagesJson(std::string_view TypeName) const;

    // Descriptors of every registered message type, sorted by name.
    [[nodiscard]] std::vector<const core::TypeDescriptor*> GetMessageTypes() const;

    // Starts a fixed tick: drops every message of the previous tick.
    void ClearMessages() noexcept;

    [[nodiscard]] bool IsIterating() const noexcept {
        return IterationLockDepth > 0;
    }

    // Iterates entities possessing all ComponentTypes in deterministic ascending EntityId order.
    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes, typename FunctionType>
        requires(!OwnedComponent<FirstType> && (!OwnedComponent<RestTypes> && ...))
    void Each(FunctionType&& Function) {
        EachIn<FirstType, RestTypes...>(*this, Function);
    }
    // Writable form for the owner of the OwnedComponents among the types (they all take KeyType).
    template <
        ReflectableComponent FirstType,
        ReflectableComponent... RestTypes,
        typename KeyType,
        typename FunctionType>
        requires(
            (OwnedComponent<FirstType> || (OwnedComponent<RestTypes> || ...)) && WritableWithKey<FirstType, KeyType> &&
            (WritableWithKey<RestTypes, KeyType> && ...)
        )
    void Each(const KeyType& /*Key*/, FunctionType&& Function) {
        EachIn<FirstType, RestTypes...>(*this, Function);
    }

    // Read-only form for readers holding a const World& (render extraction): components arrive as const references.
    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes, typename FunctionType>
    void Each(FunctionType&& Function) const {
        EachIn<FirstType, RestTypes...>(*this, Function);
    }

    // The first entity, in ascending EntityId order, holding all ComponentTypes for which
    // Predicate(EntityId, const ComponentTypes&...) is true, or an invalid EntityId (Bevy query.iter().find()).
    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes, typename PredicateType>
    [[nodiscard]] EntityId Find(PredicateType&& Predicate) const {
        EntityId Found{};
        Each<FirstType, RestTypes...>([&](EntityId Entity, const FirstType& First, const RestTypes&... Rest) {
            if (!Found.IsValid() && Predicate(Entity, First, Rest...)) {
                Found = Entity;
            }
        });
        return Found;
    }
    // The first entity holding all ComponentTypes, or an invalid EntityId when none does.
    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes>
    [[nodiscard]] EntityId Find() const {
        return Find<FirstType, RestTypes...>(
            [](EntityId /*Entity*/, const FirstType& /*First*/, const RestTypes&... /*Rest*/) {
                return true;
            }
        );
    }

    // --- Reflection / Dynamic Agent & Serialization Interface ---
    [[nodiscard]] IComponentPool* FindPoolByName(std::string_view ComponentName) noexcept;
    [[nodiscard]] const IComponentPool* FindPoolByName(std::string_view ComponentName) const noexcept;
    [[nodiscard]] std::vector<const core::TypeDescriptor*> GetRegisteredComponents() const;
    void CloneRegisteredComponentsTo(World& Target) const;

    [[nodiscard]] core::Json SerializeEntity(
        EntityId Entity,
        core::FieldFlags RequiredFlag = core::FieldFlags::Serializable
    ) const;
    // A dead entity or an unknown component name is NotFound, engine state (a write-owned component) Refused, a payload
    // the component rejects InvalidData.
    [[nodiscard]] core::Result<void> ValidateEntityComponentsJson(
        EntityId Entity,
        const core::Json& ComponentsJson,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) const;
    [[nodiscard]] core::Result<void> ApplyEntityComponentsJson(
        EntityId Entity,
        const core::Json& ComponentsJson,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    );
    // Whether every named component may be removed by an edit: NotFound for an unknown type, Refused for engine state
    // (a component with a write owner). RemoveEntityComponentsByName checks this first; edits that also change other
    // things check it before changing anything.
    [[nodiscard]] core::Result<void> CheckComponentsRemovable(std::span<const std::string> ComponentNames) const;
    [[nodiscard]] core::Result<void> RemoveEntityComponentsByName(
        EntityId Entity,
        const std::vector<std::string>& ComponentNames
    );

    // --- Deterministic Simulation Stages ---
    // Writes GlobalTransformComponent and GlobalVisibilityComponent (adding them where missing) for every entity with a
    // TransformComponent: roots copy their Transform, children combine it with their parent's GlobalTransform; an
    // Inherited (or absent) Visibility takes the parent's GlobalVisibility.
    void SyncTransforms();
    // Whether Entity is drawn: its GlobalVisibilityComponent (what SyncTransforms made of its own and its parents'
    // Visibility). An entity SyncTransforms has not reached yet counts as visible. Every reader of visibility asks
    // this.
    [[nodiscard]] bool IsVisible(EntityId Entity) const;
    // Longest parent chain SyncTransforms resolves; a deeper entity is placed as a root, so edits reject such parents.
    static constexpr u32 MaxTransformParentDepth = 8u;
    // True when Entity (invalid = a new entity) may take ParentUuid (a ChildOf parent) as its parent: the parent is
    // alive, the chain has no cycle and, with the entity's own descendants below it, is at most MaxTransformParentDepth
    // long. Otherwise the error says why.
    [[nodiscard]] core::Result<void> ValidateParent(EntityId Entity, const core::Uuid& ParentUuid) const;
    // Name of a root-only component (TypeBuilder::MarkRootOnly) the entity holds, or empty. Such an entity must not
    // have a ChildOf parent.
    [[nodiscard]] std::string FindRootOnlyComponent(EntityId Entity) const;
    // Every required component (TypeBuilder::Requires) the entity would lack and every pair of components it would hold
    // that conflict (TypeBuilder::ConflictsWith) once AddedComponents (a {"Name": {...}} object, or null) are put on
    // and RemovedComponents taken off, as one message naming all of them; empty when the entity keeps both rules.
    // Entity may be invalid (a new entity: only AddedComponents count). Every edit path calls this before it changes
    // the world and refuses the edit on a message: scene and prefab loads, prefab spawns, agent and DevTools edits.
    // Nothing is ever added or removed for you.
    [[nodiscard]] std::string FindComponentRuleErrors(
        EntityId Entity,
        const core::Json& AddedComponents = core::Json{},
        std::span<const std::string> RemovedComponents = {}
    ) const;
    // FindComponentRuleErrors for every alive entity, listing each that breaks a rule ("entity <uuid> (<name>): ...",
    // one per line); empty when none does.
    [[nodiscard]] std::string FindAllComponentRuleErrors() const;
    // FindAllComponentRuleErrors, but only when components were added or removed since the last call (empty
    // otherwise). Runtime calls it every fixed tick in builds with asserts, which catches what C++ code (tests,
    // engine modules) put together without going through a checked edit path.
    [[nodiscard]] std::string RecheckComponentRules() const;
    // Keeps "GlobalTransform and GlobalVisibility exactly where Transform is": adds them (with the Transform values,
    // exact for a root, and the entity's own Visibility) or removes them. World calls this whenever a Transform is
    // added or removed, so readers never miss a GlobalTransform.
    void MatchGlobalTransform(EntityId Entity);
    // Adds or removes the engine state that follows the component of pool InputPool (RuntimeFollowers) on Entity, so
    // it is there exactly when that component is.
    void MatchRuntimeFollowers(usize InputPool, EntityId Entity);
    // Records that the RuntimeComponent of pool RuntimePool follows pool InputPool, and gives it to every entity that
    // already holds that component.
    void AddRuntimeFollower(usize InputPool, usize RuntimePool);

    [[nodiscard]] DebugDrawBuffer& GetDebugDraw() noexcept {
        return DebugDraws;
    }
    [[nodiscard]] const DebugDrawBuffer& GetDebugDraw() const noexcept {
        return DebugDraws;
    }

    [[nodiscard]] core::Json Inspect() const;

private:
    template <TuningResource TuningType>
    void AddTuning(bool GameOwned) {
        const std::type_index Key(typeid(TuningType));
        for (const TuningSlot& Slot : Tunings) {
            PLANA_ASSERT(
                Slot.Type == Key || Slot.Name != std::string_view(TuningType::TuningName),
                "two tuning resources share one TuningName"
            );
            if (Slot.Type == Key) {
                return;
            }
        }
        SetResource(TuningType{});
        Tunings.push_back(
            TuningSlot{
                .Type = Key,
                .Name = TuningType::TuningName,
                .Descriptor = &TuningType::DescribeType(),
                .Find = [](const World& Source) -> const void* {
                    return Source.TryGetResource<TuningType>();
                },
                .Write = [](World& Target, const core::Json& Values, bool OverDefaults) -> core::Result<void> {
                    auto* const Current = Target.template TryGetResource<TuningType>();
                    TuningType Candidate = OverDefaults ? TuningType{} : *Current;
                    if (core::Result<void> Written =
                            TuningType::DescribeType().PatchFromJson(&Candidate, Values, core::FieldFlags::LiveTunable);
                        !Written) {
                        return Written;
                    }
                    *Current = std::move(Candidate);
                    return {};
                },
                .EditCopy = [](const World& Source,
                               const std::function<bool(void*)>& Edit) -> std::optional<core::Json> {
                    TuningType Copy = *Source.template TryGetResource<TuningType>();
                    if (!Edit(&Copy)) {
                        return std::nullopt;
                    }
                    return TuningType::DescribeType().ToJson(&Copy, core::FieldFlags::LiveTunable);
                },
                .GameOwned = GameOwned,
            }
        );
    }

    friend class Commands;
    // The view every system gets (plana/world/SystemWorld.h) checks access at compile time and then reaches components
    // without a WriteKey argument.
    template <typename, typename, typename, typename>
    friend class SystemWorld;

    template <ReflectableComponent RuntimeType>
        requires RuntimeComponent<RuntimeType>
    [[nodiscard]] RuntimeType* RuntimeOfMutable(EntityId Entity) {
        if (!Has<typename RuntimeType::RuntimeOf>(Entity)) {
            return nullptr;
        }
        return &GetOrAddComponent<RuntimeType>(Entity);
    }

    // Appends to Entities (alive entities, no duplicates) every descendant not already in it, level by level.
    void AppendDescendants(std::vector<EntityId>& Entities) const;
    // Destroys one alive entity only (hooks, components, slot); Despawn and ApplyCommands add the descendants.
    void DespawnSingle(EntityId Entity);
    // The queued Commands::Insert and Remove, entity by entity (ApplyCommands).
    void ApplyComponentEdits();

    // Shared body of both Each forms; WorldType is World or const World. Only the typed lookups and the
    // callback are templates; collecting and locking live in World.cpp.
    template <
        ReflectableComponent FirstType,
        ReflectableComponent... RestTypes,
        typename WorldType,
        typename FunctionType>
    static void EachIn(WorldType& Owner, FunctionType& Function) {
        auto* LeadPool = Owner.template FindPool<FirstType>();
        const auto RestPools = std::make_tuple(Owner.template FindPool<RestTypes>()...);
        const auto AllPools = std::apply(
            [&](auto*... Pool) {
                return std::array<const IComponentPool*, sizeof...(RestTypes) + 1>{LeadPool, Pool...};
            },
            RestPools
        );
        const std::vector<EntityId> Candidates = Owner.CollectIterationCandidates(AllPools);
        if (Candidates.empty()) {
            return;
        }
        const IterationGuard Guard(Owner, AllPools);
        for (const EntityId Entity : Candidates) {
            // One TryGet per pool: the pointers found here are the ones passed to Function.
            std::apply(
                [&](auto*... Pool) {
                    CallWithComponents(Function, Entity, LeadPool->TryGet(Entity), Pool->TryGet(Entity)...);
                },
                RestPools
            );
        }
    }

    template <typename FunctionType, typename... ComponentTypes>
    static void CallWithComponents(FunctionType& Function, EntityId Entity, ComponentTypes*... Components) {
        if (((Components != nullptr) && ...)) {
            Function(Entity, *Components...);
        }
    }

    // Sorted live EntityIds that hold a component in every pool; empty when a pool is missing. IteratedPools[0] leads.
    [[nodiscard]] std::vector<EntityId> CollectIterationCandidates(
        std::span<const IComponentPool* const> IteratedPools
    ) const;

    // Locks the world and InPools against structural changes for one Each call.
    class IterationGuard final {
    public:
        IterationGuard(const World& InLockedWorld, std::span<const IComponentPool* const> InPools) noexcept;
        ~IterationGuard() noexcept;
        IterationGuard(const IterationGuard&) = delete;
        IterationGuard& operator=(const IterationGuard&) = delete;

    private:
        const World& LockedWorld;
        std::span<const IComponentPool* const> LockedPools;
    };

    template <ReflectableComponent ComponentType, typename... Args>
    decltype(auto) AddOrReplaceComponent(EntityId Entity, Args&&... InArgs) {
        PLANA_ASSERT(IsAlive(Entity), "AddOrReplace called on dead or invalid EntityId");
        auto& Pool = RegisterComponent<ComponentType>();
        const bool WasThere = Pool.Contains(Entity);
        decltype(auto) Added = Pool.EmplaceOrReplace(Entity, std::forward<Args>(InArgs)...);
        if constexpr (std::is_same_v<ComponentType, TransformComponent>) {
            MatchGlobalTransform(Entity);
        }
        if (!WasThere) {
            MatchRuntimeFollowers(PoolsByType.at(std::type_index(typeid(ComponentType))), Entity);
        }
        return Added;
    }

    template <ReflectableComponent ComponentType>
    ComponentType& GetOrAddComponent(EntityId Entity) {
        if (auto* Existing = TryGetMutable<ComponentType>(Entity)) {
            return *Existing;
        }
        return AddOrReplaceComponent<ComponentType>(Entity);
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] ComponentType* TryGetMutable(EntityId Entity) noexcept {
        auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr ? Pool->TryGet(Entity) : nullptr;
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] bool RemoveComponent(EntityId Entity) {
        auto* Pool = FindPool<ComponentType>();
        const bool Removed = Pool != nullptr && Pool->Remove(Entity);
        if constexpr (std::is_same_v<ComponentType, TransformComponent>) {
            MatchGlobalTransform(Entity);
        }
        if (Removed) {
            MatchRuntimeFollowers(PoolsByType.at(std::type_index(typeid(ComponentType))), Entity);
        }
        return Removed;
    }

    struct EntitySlot {
        u32 Generation = 1;
        bool Alive = false;
        core::Uuid Id{};
    };

    [[nodiscard]] EntityId SpawnUnchecked(std::string_view Name, core::Uuid AssignedUuid);
    // The next Uuid of the seeded sequence that no alive entity has (Spawn, Commands::SpawnPrefab).
    [[nodiscard]] core::Uuid TakeSeededUuid();

    std::string SceneName = "untitled";
    std::string RequiredGameModule;
    // Alive entity count and pool sizes at the last RecheckComponentRules.
    mutable u64 LastComponentRuleCheckSignature = 0;
    u64 DeterministicSeed = 0x504C414E415F5732ULL;
    u64 NextUuidCounter = 0;
    u32 UuidNamespace = 0;

    std::vector<EntitySlot> Slots;
    std::vector<u32> FreeIndices;
    usize AliveCount = 0;

    std::unordered_map<core::Uuid, EntityId, core::UuidHasher> UuidToEntity;

    std::vector<std::unique_ptr<IComponentPool>> Pools;
    std::unordered_map<std::type_index, usize> PoolsByType;
    std::unordered_map<std::string, usize> PoolsByName;
    // By pool index: the pools of the RuntimeComponents whose RuntimeOf is that pool's component (empty for most).
    std::vector<std::vector<usize>> RuntimeFollowers;
    // Type-erased owners (shared_ptr<void> keeps the typed deleter); see SetResource.
    std::unordered_map<std::type_index, std::shared_ptr<void>> Resources;
    std::vector<GameResourceSlot> GameResources;
    std::vector<TuningSlot> Tunings;

    // One queue per request or message type: what systems send and take (requests) or write and read (messages).
    // Every queue has its type's descriptor, so agents send requests and read and write messages by name; a request
    // queue counts what waited a whole tick, a message queue keeps what was written by name until the next tick.
    struct IEventQueue {
        IEventQueue(const core::TypeDescriptor& InDescriptor, bool InIsMessage) noexcept
            : Descriptor(&InDescriptor)
            , IsMessage(InIsMessage) {}
        virtual ~IEventQueue() = default;
        [[nodiscard]] virtual usize Size() const noexcept = 0;
        // Drops every entry.
        virtual void Clear() noexcept = 0;
        // Removes the oldest Count entries.
        virtual void DropOldest(usize Count) noexcept = 0;
        // A request from its reflected JSON fields joins the queue (agents send requests by name; messages are written
        // only by systems).
        [[nodiscard]] virtual core::Result<void> PushJson(const core::Json& Fields) = 0;
        [[nodiscard]] virtual core::Json EntriesJson() const = 0;
        const core::TypeDescriptor* Descriptor = nullptr;
        bool IsMessage = false;
        // Requests (at the front) that were already pending at the last tick end.
        usize CarriedCount = 0;
    };
    template <typename EventType>
    struct EventQueue final : IEventQueue {
        EventQueue()
            : IEventQueue(EventType::DescribeType(), ReflectableMessage<EventType>) {}
        std::vector<EventType> Entries;
        [[nodiscard]] usize Size() const noexcept override {
            return Entries.size();
        }
        void Clear() noexcept override {
            Entries.clear();
            CarriedCount = 0;
        }
        void DropOldest(usize Count) noexcept override {
            Entries.erase(
                Entries.begin(),
                Entries.begin() + static_cast<std::ptrdiff_t>(std::min(Count, Entries.size()))
            );
        }
        [[nodiscard]] core::Result<void> PushJson(const core::Json& Fields) override {
            EventType Event{};
            if (core::Result<void> Written = Descriptor->PatchFromJson(&Event, Fields); !Written) {
                return Written;
            }
            Entries.push_back(std::move(Event));
            return {};
        }
        [[nodiscard]] core::Json EntriesJson() const override {
            core::Json Array = core::Json::MakeArray();
            for (const EventType& Event : Entries) {
                Array.PushBack(Descriptor->ToJson(&Event));
            }
            return Array;
        }
    };
    template <typename EventType>
    EventQueue<EventType>& GetEventQueue() {
        std::unique_ptr<IEventQueue>& Queue = EventQueues[std::type_index(typeid(EventType))];
        if (Queue == nullptr) {
            Queue = std::make_unique<EventQueue<EventType>>();
            auto& ByName = Queue->IsMessage ? MessageQueuesByName : RequestQueuesByName;
            PLANA_ASSERT(
                !ByName.contains(Queue->Descriptor->Name),
                "Duplicate request or message descriptor name registered under a different C++ type"
            );
            ByName.emplace(Queue->Descriptor->Name, Queue.get());
        }
        return static_cast<EventQueue<EventType>&>(*Queue);
    }
    // See SendRequest and WriteMessage.
    std::unordered_map<std::type_index, std::unique_ptr<IEventQueue>> EventQueues;
    std::unordered_map<std::string, IEventQueue*> RequestQueuesByName;
    std::unordered_map<std::string, IEventQueue*> MessageQueuesByName;

    Commands PendingCommands{*this};
    PrefabLibrary Prefabs;
    // Mutable so a const World can still guard its pools against structural changes while iterating them.
    mutable u32 IterationLockDepth = 0;

    DebugDrawBuffer DebugDraws;
};

}  // namespace plana::world
