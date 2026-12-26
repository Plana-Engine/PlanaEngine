#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <cstddef>
#include <functional>
#include <limits>
#include <memory>
#include <optional>
#include <queue>
#include <set>
#include <source_location>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <typeindex>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/TypeName.h"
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
#include "plana/world/Replication.h"
#include "plana/world/SystemWorldFwd.h"
#include "plana/world/TuningResource.h"

namespace plana::net {
struct NetWriteKey;
}  // namespace plana::net

namespace plana::world {

class World;
class TransformSyncCache;

// What a queued command acts on, looked up when the commands apply: the EntityRef of a prefab spawned in this tick
// works before the prefab has an EntityId. A target gone by then is skipped.
using CommandTarget = std::variant<EntityId, EntityRef>;

class Commands {
public:
    explicit Commands(World& InOwner) noexcept
        : Owner(&InOwner) {}

    EntityRef SpawnPrefab(const core::PrefabPath& Prefab, PrefabSpawnOptions Options = {});
    // nullptr once the prefab is in the world, and for an entity that no queued spawn makes.
    [[nodiscard]] const PrefabSpawnOptions* FindPendingSpawn(const EntityRef& Root) const noexcept;
    void Despawn(const CommandTarget& Target) {
        PendingDespawns.push_back(CheckTarget(Target));
    }
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType> && !AuthoringOnlyComponent<ComponentType>)
    void Insert(const CommandTarget& Target, ComponentType Value) {
        PendingComponentEdits.push_back(
            PendingComponentEdit{
                .Target = CheckTarget(Target),
                .Type = &ComponentType::DescribeType(),
                .Adds = true,
                .Apply = [Stored = std::move(Value)](auto& Edited, EntityId Entity) {
                    Edited.template AddOrReplaceComponent<ComponentType>(Entity, Stored);
                },
            }
        );
    }
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType> && !AuthoringOnlyComponent<ComponentType>)
    void Remove(const CommandTarget& Target) {
        PendingComponentEdits.push_back(
            PendingComponentEdit{
                .Target = CheckTarget(Target),
                .Type = &ComponentType::DescribeType(),
                .Adds = false,
                .Apply = [](auto& Edited, EntityId Entity) {
                    Edited.template RemoveComponent<ComponentType>(Entity);
                },
            }
        );
    }

    [[nodiscard]] bool IsEmpty() const noexcept {
        return PendingPrefabSpawns.empty() && PendingComponentEdits.empty() && PendingDespawns.empty();
    }
    void Clear() noexcept {
        PendingPrefabSpawns.clear();
        PendingComponentEdits.clear();
        PendingDespawns.clear();
    }

private:
    friend class World;

    struct PendingComponentEdit {
        CommandTarget Target;
        const core::TypeDescriptor* Type = nullptr;
        bool Adds = true;
        std::function<void(World&, EntityId)> Apply;
    };

    // Logs an invalid EntityId, such as World::Resolve gives for a prefab that has not spawned yet.
    [[nodiscard]] static CommandTarget CheckTarget(CommandTarget Target);

    World* Owner = nullptr;
    std::vector<PendingPrefabSpawn> PendingPrefabSpawns;
    std::vector<PendingComponentEdit> PendingComponentEdits;
    std::vector<CommandTarget> PendingDespawns;
};

class World {
public:
    explicit World(u64 InRandomSeed = 0x504C414E415F5732ULL);
    ~World() noexcept;

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void SetRandomSeed(u64 InSeed) noexcept;
    [[nodiscard]] u64 GetRandomSeed() const noexcept {
        return RandomSeed;
    }

    // Which machine of a multiplayer game this is. The Uuids of what it spawns differ from every other machine's.
    void SetLocalPeer(u32 Peer) noexcept {
        LocalPeer = Peer;
    }
    [[nodiscard]] u32 GetLocalPeer() const noexcept {
        return LocalPeer;
    }
    [[nodiscard]] bool IsHost() const noexcept {
        return LocalPeer == HostPeer;
    }
    // Another machine moves it; here it only follows.
    [[nodiscard]] bool IsSteeredElsewhere(EntityId Entity) const noexcept;
    [[nodiscard]] u64 GetUuidCounter() const noexcept {
        return NextUuidCounter;
    }
    void SetUuidCounter(const runtime::RuntimeWriteKey&, u64 Counter) noexcept {
        NextUuidCounter = Counter;
    }

    void SetSceneName(std::string_view Name) {
        SceneName = std::string(Name);
    }
    [[nodiscard]] const std::string& GetSceneName() const noexcept {
        return SceneName;
    }

    void SetRequiredGameModule(std::string_view ModuleName) {
        RequiredGameModule = std::string(ModuleName);
    }
    [[nodiscard]] const std::string& GetRequiredGameModule() const noexcept {
        return RequiredGameModule;
    }

    // A copy of the entities (ids, generations, Uuids, the free list), every component pool, every resource, every
    // request/message queue and the state of every SnapshotService. Not in it: the seed, the scene name.
    // Entities and Uuids spawned after a restore come out the same again.
    class Snapshot;
    [[nodiscard]] core::Result<Snapshot> CaptureSnapshot() const;
    [[nodiscard]] core::Result<void> RestoreSnapshot(const Snapshot& Saved);

    [[nodiscard]] EntityId Spawn(std::string_view Name = {});
    [[nodiscard]] EntityId SpawnWithUuid(std::string_view Name, core::Uuid Id);
    [[nodiscard]] EntityId SpawnAtRuntime(const runtime::RuntimeWriteKey& Key, std::string_view Name, core::Uuid Id);
    [[nodiscard]] bool IsSpawnedAtRuntime(EntityId Entity) const noexcept;
    void Despawn(EntityId Entity);
    [[nodiscard]] std::vector<EntityId> CollectWithDescendants(EntityId Entity) const;
    // The alive entities given, and everything under any of them once.
    [[nodiscard]] std::vector<EntityId> CollectWithDescendants(std::span<const EntityId> Entities) const;
    void Clear();

    [[nodiscard]] bool IsAlive(EntityId Entity) const noexcept;
    [[nodiscard]] usize GetAliveEntityCount() const noexcept {
        return AliveCount;
    }
    // Entities looked at so far by Each, Find and the searches by name or parent: work that tests can count, because it
    // does not depend on the machine's speed (tests/runtime/TestWorkCounts.cpp).
    [[nodiscard]] u64 GetVisitedEntityCount() const noexcept {
        return VisitedEntityCount;
    }

    [[nodiscard]] core::Uuid GetUuid(EntityId Entity) const noexcept;
    [[nodiscard]] EntityId FindEntityByUuid(const core::Uuid& Id) const noexcept;
    [[nodiscard]] EntityId FindEntityByName(std::string_view Name) const noexcept;
    // Wanted, or with the first number that makes it a name no entity has: "Cube", "Cube 2", "Cube 3".
    [[nodiscard]] std::string MakeUniqueName(std::string_view Wanted) const;

    [[nodiscard]] EntityRef MakeRef(EntityId Entity) const noexcept;
    [[nodiscard]] EntityId Resolve(const EntityRef& Ref) const noexcept;
    EntityId Resolve(EntityRef& Ref) const noexcept;

    [[nodiscard]] std::vector<EntityId> GetAliveEntitiesSorted() const;

    [[nodiscard]] Commands& GetCommands() noexcept {
        return PendingCommands;
    }
    void ApplyCommands();
    [[nodiscard]] PrefabLibrary& GetPrefabs() noexcept {
        return Prefabs;
    }
    [[nodiscard]] const PrefabLibrary& GetPrefabs() const noexcept {
        return Prefabs;
    }
    void SetPrefabs(PrefabLibrary Library) {
        Prefabs = std::move(Library);
    }
    // A component as the root of a prefab has it, for an entity that takes over the prefab's values.
    template <ReflectableComponent ComponentType>
    [[nodiscard]] core::Result<ComponentType> ReadPrefabRoot(const core::PrefabPath& Prefab) {
        const core::Result<std::shared_ptr<const PrefabTemplate>> Template = Prefabs.GetOrLoad(*this, Prefab);
        if (!Template) {
            return core::Fail(Template.error());
        }
        const core::TypeDescriptor& Type = ComponentType::DescribeType();
        const core::Json* const Saved = (*Template)->Entities.front().Components.Find(Type.Name);
        if (Saved == nullptr) {
            return core::Fail(
                core::ErrorCode::NotFound,
                std::format("prefab '{}': its root has no {}", Prefab.GetPath(), Type.Name)
            );
        }
        ComponentType Value{};
        if (core::Result<void> Read = Type.PatchFromJson(&Value, *Saved, core::FieldFilter::Saved); !Read) {
            return core::Fail(std::move(Read).error());
        }
        return Value;
    }

    template <ReflectableComponent ComponentType>
    const ComponentPool<ComponentType>& RegisterComponent() {
        return EnsurePool<ComponentType>();
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] const ComponentPool<ComponentType>* FindPool() const noexcept {
        return FindStoragePool<ComponentType>();
    }

    template <ValueComponent ComponentType>
        requires(!OwnedComponent<ComponentType>)
    void Set(
        EntityId Entity,
        const ComponentType& Value,
        std::source_location Where = std::source_location::current()
    ) {
        SetComponent(Entity, Value, Where);
    }

    template <ValueComponent ComponentType>
        requires OwnedComponent<ComponentType>
    void Set(
        const typename ComponentType::WriteKey&,
        EntityId Entity,
        const ComponentType& Value,
        std::source_location Where = std::source_location::current()
    ) {
        SetComponent(Entity, Value, Where);
    }

    template <ReflectableComponent ComponentType, typename... Args>
        requires(!OwnedComponent<ComponentType>)
    ComponentAccess<ComponentType>& AddOrReplace(EntityId Entity, Args&&... InArgs) {
        return AddOrReplaceComponent<ComponentType>(Entity, std::forward<Args>(InArgs)...);
    }
    template <ReflectableComponent ComponentType, typename... Args>
        requires OwnedComponent<ComponentType>
    ComponentAccess<ComponentType>& AddOrReplace(
        const typename ComponentType::WriteKey&,
        EntityId Entity,
        Args&&... InArgs
    ) {
        return AddOrReplaceComponent<ComponentType>(Entity, std::forward<Args>(InArgs)...);
    }
    template <ReflectableComponent ComponentType, typename... Args>
        requires OwnedComponent<ComponentType>
    ComponentAccess<ComponentType>& AddOrReplace(EntityId Entity, Args&&... InArgs) = delete;

    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType>)
    ComponentAccess<ComponentType>& GetOrAdd(EntityId Entity) {
        return GetOrAddComponent<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    ComponentAccess<ComponentType>& GetOrAdd(const typename ComponentType::WriteKey&, EntityId Entity) {
        return GetOrAddComponent<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    ComponentAccess<ComponentType>& GetOrAdd(EntityId Entity) = delete;

    template <ReflectableComponent ComponentType>
    [[nodiscard]] bool Has(EntityId Entity) const noexcept {
        const auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr && Pool->Contains(Entity);
    }

    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType>)
    [[nodiscard]] ComponentAccess<ComponentType>* TryGet(EntityId Entity) noexcept {
        return TryGetMutable<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    [[nodiscard]] ComponentAccess<ComponentType>* TryGet(
        const typename ComponentType::WriteKey&,
        EntityId Entity
    ) noexcept {
        return TryGetMutable<ComponentType>(Entity);
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] const ComponentType* TryGet(EntityId Entity) const noexcept {
        const auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr ? Pool->TryGet(Entity) : nullptr;
    }
    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType>)
    [[nodiscard]] ComponentAccess<ComponentType>* TryGet(const EntityRef& Ref) noexcept {
        return TryGet<ComponentType>(Resolve(Ref));
    }
    template <ReflectableComponent ComponentType>
    [[nodiscard]] const ComponentType* TryGet(const EntityRef& Ref) const noexcept {
        return TryGet<ComponentType>(Resolve(Ref));
    }

    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType>)
    [[nodiscard]] ComponentAccess<ComponentType>& Get(
        EntityId Entity,
        std::source_location Where = std::source_location::current()
    ) noexcept {
        auto* const Found = TryGetMutable<ComponentType>(Entity);
        if (Found == nullptr) [[unlikely]] {
            FailMissing(Entity, ComponentType::DescribeType().Name, Where);
        }
        return *Found;
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    [[nodiscard]] ComponentAccess<ComponentType>& Get(
        const typename ComponentType::WriteKey& Key,
        EntityId Entity,
        std::source_location Where = std::source_location::current()
    ) noexcept {
        auto* const Found = TryGet<ComponentType>(Key, Entity);
        if (Found == nullptr) [[unlikely]] {
            FailMissing(Entity, ComponentType::DescribeType().Name, Where);
        }
        return *Found;
    }
    template <ReflectableComponent ComponentType>
    [[nodiscard]] const ComponentType& Get(
        EntityId Entity,
        std::source_location Where = std::source_location::current()
    ) const noexcept {
        const auto* const Found = TryGet<ComponentType>(Entity);
        if (Found == nullptr) [[unlikely]] {
            FailMissing(Entity, ComponentType::DescribeType().Name, Where);
        }
        return *Found;
    }

    template <ReflectableComponent ComponentType>
        requires(!OwnedComponent<ComponentType>)
    void Remove(EntityId Entity) {
        RemoveComponent<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    void Remove(const typename ComponentType::WriteKey&, EntityId Entity) {
        RemoveComponent<ComponentType>(Entity);
    }
    template <ReflectableComponent ComponentType>
        requires OwnedComponent<ComponentType>
    void Remove(EntityId Entity) = delete;

    template <ReflectableComponent RuntimeType>
        requires RuntimeComponent<RuntimeType>
    [[nodiscard]] ComponentAccess<RuntimeType>* TryGetOrAddRuntime(
        const typename RuntimeType::WriteKey&,
        EntityId Entity
    ) {
        return TryGetOrAddRuntimeComponent<RuntimeType>(Entity);
    }

    template <std::copyable ResourceType>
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
        ResourceCopies.try_emplace(
            Key,
            ResourceCopy{
                .Clone = [](const void* Source) -> std::shared_ptr<void> {
                    return std::make_shared<ResourceType>(*static_cast<const ResourceType*>(Source));
                },
                .Assign =
                    [](void* Target, const void* Source) {
                        *static_cast<ResourceType*>(Target) = *static_cast<const ResourceType*>(Source);
                    },
            }
        );
        return Stored;
    }

    template <EngineService ServiceType>
    void SetService(ServiceType& Service) {
        Resources.insert_or_assign(
            std::type_index(typeid(ServiceType)),
            std::shared_ptr<void>(std::shared_ptr<void>{}, static_cast<void*>(&Service))
        );
        if constexpr (SnapshotService<ServiceType>) {
            ServiceCopies.try_emplace(
                std::type_index(typeid(ServiceType)),
                ServiceCopy{
                    .Capture = [](const void* Source) -> core::Result<std::shared_ptr<const void>> {
                        auto Captured = static_cast<const ServiceType*>(Source)->CaptureSnapshot();
                        if (!Captured) {
                            return core::Fail(std::move(Captured).error());
                        }
                        using SnapshotType = std::remove_reference_t<decltype(*Captured)>;
                        return std::make_shared<const SnapshotType>(*std::move(Captured));
                    },
                    .Restore = [](void* Target, const void* Saved) -> core::Result<void> {
                        using SnapshotType =
                            std::remove_reference_t<decltype(*std::declval<const ServiceType&>().CaptureSnapshot())>;
                        return static_cast<ServiceType*>(Target)->RestoreSnapshot(
                            *static_cast<const SnapshotType*>(Saved)
                        );
                    },
                }
            );
        }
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
    void RemoveResource() {
        Resources.erase(std::type_index(typeid(ResourceType)));
    }

    template <GameResource ResourceType>
    void RegisterGameResource() {
        static_assert(
            core::TypeName<ResourceType>().ends_with("Resource"),
            "a game resource type is named <Name>Resource"
        );
        const core::TypeDescriptor& Descriptor = ResourceType::DescribeType();
        SetResource(ResourceType{});
        const std::type_index Key(typeid(ResourceType));
        for (const GameResourceSlot& Slot : GameResources) {
            PLANA_VERIFY(
                Slot.Type == Key || Slot.Descriptor->Name != Descriptor.Name,
                "game resource name '{}' is registered under two C++ types: rename one",
                Descriptor.Name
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
                .FindToEdit = [](World& Target) -> void* {
                    return Target.TryGetResource<ResourceType>();
                },
                .Reset =
                    [](World& Target) {
                        Target.SetResource(ResourceType{});
                    },
                .OnSceneLoad = ResourceType::OnSceneLoad,
                .Copy = [](const World& Source) -> GameResourceSetter {
                    return [Value = *Source.TryGetResource<ResourceType>()](World& Target) {
                        Target.SetResource(Value);
                    };
                },
                .Read = [](const core::Json& Fields, core::FieldFilter Filter) -> core::Result<GameResourceSetter> {
                    ResourceType Value{};
                    if (core::Result<void> Patched = ResourceType::DescribeType().PatchFromJson(&Value, Fields, Filter);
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

    [[nodiscard]] std::span<const GameResourceSlot> GetGameResources() const noexcept {
        return GameResources;
    }

    template <TuningResource TuningType>
    void RegisterTuning() {
        AddTuning<TuningType>(false);
    }
    template <TuningResource TuningType>
    void RegisterGameTuning() {
        AddTuning<TuningType>(true);
    }

    [[nodiscard]] std::span<const TuningSlot> GetTunings() const noexcept {
        return Tunings;
    }
    [[nodiscard]] const TuningSlot* FindTuning(std::string_view Name) const noexcept;

    template <TuningResource TuningType>
    [[nodiscard]] const TuningType& GetTuning() const {
        const auto* const Found = TryGetResource<TuningType>();
        PLANA_VERIFY(Found != nullptr, "tuning '{}' is not registered in this World", TuningType::TuningName);
        return *Found;
    }

    template <TuningResource TuningType>
    [[nodiscard]] u64 GetTuningRevision() const noexcept {
        const TuningSlot* const Slot = FindTuning(TuningType::TuningName);
        return Slot != nullptr ? Slot->Revision : 0u;
    }

    [[nodiscard]] core::Result<void> PatchTuning(std::string_view Name, const core::Json& Values);
    [[nodiscard]] core::Result<void> ReplaceTuning(std::string_view Name, const core::Json& Values);
    void MarkTuningSaved(std::string_view Name);
    void NoteTuningFileError(std::string_view Name, std::string Error);
    [[nodiscard]] core::Json TuningToJson(std::string_view Name, core::FieldFilter Filter) const;

    [[nodiscard]] core::Json SerializeGameResources(core::FieldFilter Filter) const;
    [[nodiscard]] core::Json SerializeResourcesKeptAcrossScenes() const;
    [[nodiscard]] std::vector<GameResourceSetter> CopyResourcesKeptAcrossScenes() const;
    [[nodiscard]] core::Result<std::vector<GameResourceSetter>> ReadGameResources(
        const core::Json& Values,
        core::FieldFilter Filter
    ) const;

    template <ReflectableRequest RequestType>
    void RegisterRequest() {
        GetEventQueue<RequestType>();
    }

    template <ReflectableRequest RequestType>
    void SendRequest(RequestType Request) {
        GetEventQueue<RequestType>().Entries.push_back(std::move(Request));
    }

    template <ReflectableRequest RequestType>
    [[nodiscard]] std::vector<RequestType> TakeRequests() {
        EventQueue<RequestType>& Queue = GetEventQueue<RequestType>();
        Queue.WaitedOneTickCount = 0;
        return std::exchange(Queue.Entries, {});
    }

    // For a request that makes sense once a tick: the last one counts, and a warning names it when others came before.
    template <ReflectableRequest RequestType>
    [[nodiscard]] std::optional<RequestType> TakeLastRequest() {
        WarnAboutOverruledRequests(GetEventQueue<RequestType>());
        std::vector<RequestType> Requests = TakeRequests<RequestType>();
        return Requests.empty() ? std::nullopt : std::optional(std::move(Requests.back()));
    }

    [[nodiscard]] core::Result<void> SendRequestJson(std::string_view TypeName, const core::Json& Fields);

    [[nodiscard]] std::vector<const core::TypeDescriptor*> GetRequestTypes() const;
    // Every request no system has taken yet, in the form of a replay's repeated_changes: {"request", "fields"}.
    [[nodiscard]] core::Json WaitingRequestsToJson() const;

    struct UntakenRequests {
        std::string TypeName;
        usize Count = 0;
    };
    [[nodiscard]] std::vector<UntakenRequests> EndRequestTick();

    template <ReflectableMessage MessageType>
    void RegisterMessage() {
        GetEventQueue<MessageType>();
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

    template <ReflectableMessage MessageType>
    [[nodiscard]] std::span<const MessageType> ReadMessages() const {
        const auto Found = EventQueues.find(std::type_index(typeid(MessageType)));
        if (Found == EventQueues.end()) {
            return {};
        }
        return static_cast<const EventQueue<MessageType>&>(*Found->second).Entries;
    }

    [[nodiscard]] core::Result<core::Json> ReadMessagesJson(std::string_view TypeName) const;

    [[nodiscard]] std::vector<const core::TypeDescriptor*> GetMessageTypes() const;

    void ClearMessages() noexcept;

    [[nodiscard]] bool IsIterating() const noexcept {
        return IterationLockDepth > 0;
    }

    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes, typename FunctionType>
        requires(!OwnedComponent<FirstType> && (!OwnedComponent<RestTypes> && ...))
    void Each(FunctionType&& Function) {
        EachIn<FirstType, RestTypes...>(*this, Function);
    }
    template <
        ReflectableComponent FirstType,
        ReflectableComponent... RestTypes,
        typename KeyType,
        typename FunctionType>
        requires(
            (OwnedComponent<FirstType> || (OwnedComponent<RestTypes> || ...)) && WritableWithKey<FirstType, KeyType> &&
            (WritableWithKey<RestTypes, KeyType> && ...)
        )
    void Each(const KeyType&, FunctionType&& Function) {
        EachIn<FirstType, RestTypes...>(*this, Function);
    }

    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes, typename FunctionType>
    void Each(FunctionType&& Function) const {
        EachIn<FirstType, RestTypes...>(*this, Function);
    }

    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes, typename PredicateType>
    [[nodiscard]] EntityId Find(PredicateType&& Predicate) const {
        return FindIn<FirstType, RestTypes...>(*this, Predicate);
    }
    template <ReflectableComponent FirstType, ReflectableComponent... RestTypes>
    [[nodiscard]] EntityId Find() const {
        return Find<FirstType, RestTypes...>([](EntityId, const FirstType&, const RestTypes&...) {
            return true;
        });
    }

    [[nodiscard]] const IComponentPool* FindPoolByName(std::string_view ComponentName) const noexcept;
    [[nodiscard]] std::vector<const core::TypeDescriptor*> GetRegisteredComponents() const;
    [[nodiscard]] std::vector<const IComponentPool*> GetEntityComponentPools(EntityId Entity) const;
    void CloneRegisteredComponentsTo(World& Target) const;

    [[nodiscard]] core::Json SerializeEntity(EntityId Entity, core::FieldFilter Filter) const;
    [[nodiscard]] core::Result<void> ValidateEntityComponentsJson(
        EntityId Entity,
        const core::Json& ComponentsJson,
        core::FieldFilter Filter
    ) const;
    [[nodiscard]] core::Result<void> ApplyEntityComponentsJson(
        EntityId Entity,
        const core::Json& ComponentsJson,
        core::FieldFilter Filter
    );
    [[nodiscard]] core::Result<void> RestoreEngineStateJson(
        const runtime::RuntimeWriteKey& Key,
        EntityId Entity,
        const core::Json& ComponentsJson
    );
    // What another machine decided, taken over here: also into engine state that only its own module writes otherwise.
    // Adds the component when it is missing. Edit gets a copy and returns whether to keep it.
    [[nodiscard]] bool EditFromPeer(
        const net::NetWriteKey& Key,
        EntityId Entity,
        const IComponentPool& Pool,
        const std::function<bool(void*)>& Edit
    );
    void RemoveFromPeer(const net::NetWriteKey& Key, EntityId Entity, const IComponentPool& Pool);
    [[nodiscard]] core::Result<void> SpawnFromPeer(const net::NetWriteKey& Key, const PendingPrefabSpawn& Spawn);
    // Adds the ReplicatedComponent to every entity that all machines of a multiplayer game must see.
    void ShareAllWithPeers(const net::NetWriteKey& Key);
    void ShareWithPeers(const net::NetWriteKey& Key, EntityId Entity);
    // From now until TakeLastValues, notes the last values of every shared entity that is despawned.
    void KeepLastValues(const net::NetWriteKey& Key);
    [[nodiscard]] std::vector<LastValues> TakeLastValues(const net::NetWriteKey& Key);
    [[nodiscard]] core::Result<void> CheckComponentsRemovable(std::span<const std::string> ComponentNames) const;
    [[nodiscard]] core::Result<void> RemoveEntityComponentsByName(
        EntityId Entity,
        const std::vector<std::string>& ComponentNames
    );

    void SyncTransforms();
    static constexpr u32 MaxTransformParentDepth = 8u;
    [[nodiscard]] core::Result<void> ValidateParent(EntityId Entity, const core::Uuid& ParentUuid) const;
    // The same for an entity still to be made, with SubtreeHeight levels of descendants.
    [[nodiscard]] core::Result<void> ValidateParentOfNewEntity(const core::Uuid& ParentUuid, u32 SubtreeHeight) const;
    // The first component that only works without a parent; empty when there is none.
    [[nodiscard]] std::string FindRootOnlyComponent(EntityId Entity) const;
    [[nodiscard]] std::string FindRootOnlyComponent(const core::Json& Components) const;
    [[nodiscard]] std::string FindComponentRuleErrors(
        EntityId Entity,
        const core::Json& AddedComponents = core::Json{},
        std::span<const std::string> RemovedComponents = {}
    ) const;
    [[nodiscard]] std::string FindAllComponentRuleErrors() const;
    [[nodiscard]] std::string RecheckComponentRules();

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
        static_assert(core::TypeName<TuningType>().ends_with("Params"), "a tuning type is named <Name>Params");
        const std::type_index Key(typeid(TuningType));
        for (const TuningSlot& Slot : Tunings) {
            PLANA_VERIFY(
                Slot.Type == Key || Slot.Name != std::string_view(TuningType::TuningName),
                "tuning name '{}' is registered under two C++ types: rename one",
                TuningType::TuningName
            );
            if (Slot.Type == Key) {
                return;
            }
        }
        const TuningType DefaultValues{};
        SetResource(DefaultValues);
        Tunings.push_back(
            TuningSlot{
                .Type = Key,
                .Name = TuningType::TuningName,
                .Descriptor = &TuningType::DescribeType(),
                .Defaults = TuningType::DescribeType().ToJson(&DefaultValues, core::FieldFilter::Saved),
                .Saved = TuningType::DescribeType().ToJson(&DefaultValues, core::FieldFilter::InFile),
                .Find = [](const World& Source) -> const void* {
                    return Source.TryGetResource<TuningType>();
                },
                .Write = [](World& Target, const core::Json& Values, TuningWriteStart Start) -> core::Result<void> {
                    auto* const Current = Target.template TryGetResource<TuningType>();
                    TuningType Candidate = Start == TuningWriteStart::Defaults ? TuningType{} : *Current;
                    if (core::Result<void> Written =
                            TuningType::DescribeType().PatchFromJson(&Candidate, Values, core::FieldFilter::Editable);
                        !Written) {
                        return Written;
                    }
                    *Current = std::move(Candidate);
                    return {};
                },
                .Check = [](const core::Json& Values) -> core::Result<void> {
                    TuningType Candidate{};
                    return TuningType::DescribeType().PatchFromJson(&Candidate, Values, core::FieldFilter::Editable);
                },
                .GameOwned = GameOwned,
            }
        );
    }

    template <ReflectableComponent ComponentType>
    ComponentPool<ComponentType>& EnsurePool() {
        static_assert(
            core::TypeName<ComponentType>().ends_with("Component"),
            "a component type is named <Name>Component"
        );
        static_assert(
            core::ReflectedName<ComponentType>().ends_with("Runtime") == RuntimeComponent<ComponentType>,
            "a <Name>RuntimeComponent and `using RuntimeOf = <Name>Component;` go together"
        );
        static_assert(
            !OwnedComponent<ComponentType> || RuntimeComponent<ComponentType> ||
                core::ReflectedName<ComponentType>().starts_with("Global"),
            "a component with a WriteKey is a <Name>RuntimeComponent or a Global<Name>Component"
        );
        if (auto* const Existing = FindStoragePool<ComponentType>()) {
            return *Existing;
        }

        const core::TypeDescriptor& Descriptor = ComponentType::DescribeType();
        usize InputPool = 0;
        if constexpr (RuntimeComponent<ComponentType>) {
            using InputType = typename ComponentType::RuntimeOf;
            RegisterComponent<InputType>();
            InputPool = PoolIndexOfType<InputType>();
        }
        auto PoolPtr = std::make_unique<ComponentPool<ComponentType>>(Descriptor);
        auto* RawPtr = PoolPtr.get();
        const usize PoolIndex = AddPool(std::move(PoolPtr));
        if constexpr (RuntimeComponent<ComponentType>) {
            AddRuntimeFollower(InputPool, PoolIndex);
        }
        return *RawPtr;
    }

    template <ReflectableComponent ComponentType, typename SelfType>
    [[nodiscard]] auto* FindStoragePool(this SelfType& Self) noexcept {
        using Pool = ComponentPool<ComponentType>;
        using Storage = std::conditional_t<std::is_const_v<SelfType>, const Pool, Pool>;
        const usize Index = Self.template PoolIndexOfType<ComponentType>();
        return Index == NoPool ? nullptr : static_cast<Storage*>(Self.Pools[Index].get());
    }

    usize AddPool(std::unique_ptr<IComponentPool> Pool);
    static constexpr usize NoPool = std::numeric_limits<usize>::max();
    struct PoolOfType {
        std::type_index Type = typeid(IComponentPool);
        usize Index = NoPool;
    };
    [[nodiscard]] usize PoolIndexOf(usize NameNumber, std::type_index Type) const noexcept {
        if (NameNumber >= PoolsByNameNumber.size() || PoolsByNameNumber[NameNumber].Type != Type) {
            return NoPool;
        }
        return PoolsByNameNumber[NameNumber].Index;
    }
    template <ReflectableComponent ComponentType>
    [[nodiscard]] usize PoolIndexOfType() const {
        return PoolIndexOf(NameNumberOf<ComponentType>(), typeid(ComponentType));
    }
    [[nodiscard]] std::optional<usize> FindPoolIndex(std::string_view Name) const noexcept;
    enum class PatchTarget { Authored, EngineState };
    [[nodiscard]] core::Result<usize> ResolvePatchPool(std::string_view Name, PatchTarget Target) const;
    [[nodiscard]] core::Result<void> PatchComponents(
        EntityId Entity,
        const core::Json& ComponentsJson,
        core::FieldFilter Filter,
        PatchTarget Target
    );

    template <ValueComponent ComponentType>
    void SetComponent(EntityId Entity, const ComponentType& Value, std::source_location Where) {
        auto* Pool = FindStoragePool<ComponentType>();
        PLANA_VERIFY(Pool != nullptr, "component is not registered");
        if (!Pool->Set(Entity, Value)) [[unlikely]] {
            ReportMissing(Entity, ComponentType::DescribeType().Name, Where);
        }
    }

    void ReportMissing(EntityId Entity, std::string_view ComponentName, std::source_location Where) const noexcept;
    // For a caller that has nothing to go on with.
    [[noreturn]] void FailMissing(
        EntityId Entity,
        std::string_view ComponentName,
        std::source_location Where
    ) const noexcept;

    friend class Commands;
    template <typename, typename, typename, typename>
    friend class SystemWorld;

    template <ReflectableComponent RuntimeType>
        requires RuntimeComponent<RuntimeType>
    [[nodiscard]] ComponentAccess<RuntimeType>* TryGetOrAddRuntimeComponent(EntityId Entity) {
        if (!Has<typename RuntimeType::RuntimeOf>(Entity)) {
            return nullptr;
        }
        return &GetOrAddComponent<RuntimeType>(Entity);
    }

    void AppendDescendants(std::vector<EntityId>& Entities) const;
    void DespawnSingle(EntityId Entity);
    [[nodiscard]] LastValues ReadLastValues(EntityId Entity) const;
    void SpawnPendingPrefabs();
    // Gives every entity of the new instance.
    [[nodiscard]] core::Result<std::vector<EntityId>> SpawnPrefabAtRuntime(const PendingPrefabSpawn& Spawn);
    // Only the host makes, removes and changes the parts of what all machines share. A rule runs on every machine, so
    // what it asks for here comes from the host too.
    [[nodiscard]] bool IsLeftToHost(EntityId Entity) const noexcept;
    [[nodiscard]] bool IsLeftToHost(EntityId Entity, const Commands::PendingComponentEdit& Edit) const;
    [[nodiscard]] bool MustBeShared(EntityId Entity) const;
    [[nodiscard]] EntityId FindTarget(const CommandTarget& Target) const noexcept;
    void ApplyComponentEdits();
    void DespawnPending();
    void MatchGlobalTransform(EntityId Entity);
    void MatchRuntimeFollowers(usize InputPool, EntityId Entity);
    void AddRuntimeFollower(usize InputPool, usize RuntimePool);
    [[nodiscard]] core::Result<u32> CountAncestors(EntityId Entity, const core::Uuid& ParentUuid) const;
    [[nodiscard]] static core::Result<void> CheckDepth(u32 Ancestors, u32 SubtreeHeight);
    [[nodiscard]] u32 MeasureSubtreeHeight(EntityId Entity) const;
    [[nodiscard]] std::set<std::string> GetComponentNames(EntityId Entity) const;
    [[nodiscard]] std::string CheckComponentRules(const std::set<std::string>& Held) const;

    template <ReflectableComponent... ComponentTypes, typename WorldType, typename FunctionType>
    static void EachIn(WorldType& Owner, FunctionType& Function) {
        auto Visit = [&](EntityId Entity, auto&... Components) {
            Function(Entity, Components...);
            return false;
        };
        FindIn<ComponentTypes...>(Owner, Visit);
    }

    template <ReflectableComponent... ComponentTypes, typename WorldType, typename PredicateType>
    static EntityId FindIn(WorldType& Owner, PredicateType& Predicate) {
        const auto Pools = std::make_tuple(Owner.template FindStoragePool<ComponentTypes>()...);
        return std::apply(
            [&](auto*... Pool) -> EntityId {
                const std::array<const IComponentPool*, sizeof...(ComponentTypes)> AllPools{Pool...};
                const auto Candidates = IterationCandidates(AllPools);
                if (Candidates.empty()) {
                    return {};
                }
                const IterationGuard Guard(Owner, AllPools);
                for (const EntityId Entity : Candidates) {
                    ++Owner.VisitedEntityCount;
                    if (Owner.IsAlive(Entity) && Matches(Predicate, Entity, Pool->TryGet(Entity)...)) {
                        return Entity;
                    }
                }
                return {};
            },
            Pools
        );
    }

    template <typename PredicateType, typename... ComponentTypes>
    [[nodiscard]] static bool Matches(PredicateType& Predicate, EntityId Entity, ComponentTypes*... Components) {
        return ((Components != nullptr) && ...) && Predicate(Entity, *Components...);
    }

    [[nodiscard]] static std::span<const EntityId> IterationCandidates(
        std::span<const IComponentPool* const> IteratedPools
    );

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
    ComponentAccess<ComponentType>& AddOrReplaceComponent(EntityId Entity, Args&&... InArgs) {
        PLANA_ASSERT(IsAlive(Entity), "AddOrReplace called on dead or invalid EntityId");
        auto& Pool = EnsurePool<ComponentType>();
        const bool WasThere = Pool.Contains(Entity);
        auto& Added = Pool.EmplaceOrReplace(Entity, std::forward<Args>(InArgs)...);
        if constexpr (std::is_same_v<ComponentType, TransformComponent>) {
            MatchGlobalTransform(Entity);
        }
        if (!WasThere) {
            MatchRuntimeFollowers(PoolIndexOfType<ComponentType>(), Entity);
        }
        return Added;
    }

    template <ReflectableComponent ComponentType>
    ComponentAccess<ComponentType>& GetOrAddComponent(EntityId Entity) {
        if (auto* Existing = TryGetMutable<ComponentType>(Entity)) {
            return *Existing;
        }
        return AddOrReplaceComponent<ComponentType>(Entity);
    }

    template <ReflectableComponent ComponentType>
    [[nodiscard]] ComponentAccess<ComponentType>* TryGetMutable(EntityId Entity) noexcept {
        auto* Pool = FindStoragePool<ComponentType>();
        return Pool != nullptr ? Pool->TryGet(Entity) : nullptr;
    }

    template <ReflectableComponent ComponentType>
    void RemoveComponent(EntityId Entity) {
        auto* Pool = FindStoragePool<ComponentType>();
        if (Pool == nullptr || !Pool->Contains(Entity)) {
            return;
        }
        Pool->Remove(Entity);
        if constexpr (std::is_same_v<ComponentType, TransformComponent>) {
            MatchGlobalTransform(Entity);
        }
        MatchRuntimeFollowers(PoolIndexOfType<ComponentType>(), Entity);
    }

    struct EntitySlot {
        u32 Generation = 1;
        bool Alive = false;
        core::Uuid Id{};

        void Release() noexcept {
            Alive = false;
            Id = core::Uuid{};
            // Generation 0 is an invalid EntityId.
            Generation = std::max(Generation + 1u, 1u);
        }
    };

    [[nodiscard]] EntityId SpawnUnchecked(std::string_view Name, core::Uuid AssignedUuid);
    [[nodiscard]] core::Uuid TakeSeededUuid();

    std::string SceneName = "untitled";
    std::string RequiredGameModule;
    std::vector<u64> CheckedMembershipRevisions;
    u64 RandomSeed = 0x504C414E415F5732ULL;
    u64 NextUuidCounter = 0;
    u32 LocalPeer = HostPeer;

    std::vector<EntitySlot> Slots;
    std::priority_queue<u32, std::vector<u32>, std::greater<>> FreeIndices;
    usize AliveCount = 0;

    std::unordered_map<core::Uuid, EntityId, core::UuidHasher> UuidToEntity;

    std::vector<std::unique_ptr<IComponentPool>> Pools;
    std::unique_ptr<TransformSyncCache> TransformCache;
    std::vector<PoolOfType> PoolsByNameNumber;
    std::unordered_map<core::StringId, usize, core::StringIdHasher> PoolsByName;
    std::vector<std::vector<usize>> RuntimeFollowers;
    // Of the components that can make their entity one that all machines of a multiplayer game share.
    std::vector<usize> SharingPools;
    std::optional<std::vector<LastValues>> KeptLastValues;
    std::unordered_map<std::type_index, std::shared_ptr<void>> Resources;
    struct ResourceCopy {
        std::shared_ptr<void> (*Clone)(const void* Source) = nullptr;
        void (*Assign)(void* Target, const void* Source) = nullptr;
    };
    std::unordered_map<std::type_index, ResourceCopy> ResourceCopies;
    struct ServiceCopy {
        core::Result<std::shared_ptr<const void>> (*Capture)(const void* Source) = nullptr;
        core::Result<void> (*Restore)(void* Target, const void* Saved) = nullptr;
    };
    std::unordered_map<std::type_index, ServiceCopy> ServiceCopies;
    std::vector<GameResourceSlot> GameResources;
    std::vector<TuningSlot> Tunings;

    struct IEventQueue {
        IEventQueue(const core::TypeDescriptor& InDescriptor, bool InIsMessage) noexcept
            : Descriptor(&InDescriptor)
            , IsMessage(InIsMessage) {}
        virtual ~IEventQueue() = default;
        [[nodiscard]] virtual usize Size() const noexcept = 0;
        virtual void Clear() noexcept = 0;
        virtual void DropOldest(usize Count) noexcept = 0;
        [[nodiscard]] virtual core::Result<void> PushJson(const core::Json& Fields) = 0;
        [[nodiscard]] virtual core::Json EntriesJson() const = 0;
        [[nodiscard]] virtual std::unique_ptr<IEventQueue> CloneEntries() const = 0;
        virtual void RestoreEntries(const IEventQueue& Saved) = 0;
        const core::TypeDescriptor* Descriptor = nullptr;
        bool IsMessage = false;
        usize WaitedOneTickCount = 0;
    };
    template <typename EventType>
    struct EventQueue final : IEventQueue {
        static_assert(
            core::TypeName<EventType>().ends_with(ReflectableMessage<EventType> ? "Message" : "Request"),
            "a message type is named <Name>Message and a request type <Name>Request"
        );
        EventQueue()
            : IEventQueue(EventType::DescribeType(), ReflectableMessage<EventType>) {}
        std::vector<EventType> Entries;
        [[nodiscard]] usize Size() const noexcept override {
            return Entries.size();
        }
        void Clear() noexcept override {
            Entries.clear();
            WaitedOneTickCount = 0;
        }
        void DropOldest(usize Count) noexcept override {
            Entries.erase(
                Entries.begin(),
                Entries.begin() + static_cast<std::ptrdiff_t>(std::min(Count, Entries.size()))
            );
        }
        [[nodiscard]] core::Result<void> PushJson(const core::Json& Fields) override {
            EventType Event{};
            if (core::Result<void> Written = Descriptor->PatchFromJson(&Event, Fields, core::FieldFilter::All);
                !Written) {
                return Written;
            }
            Entries.push_back(std::move(Event));
            return {};
        }
        [[nodiscard]] core::Json EntriesJson() const override {
            core::Json Array = core::Json::MakeArray();
            for (const EventType& Event : Entries) {
                Array.PushBack(Descriptor->ToJson(&Event, core::FieldFilter::Saved));
            }
            return Array;
        }
        [[nodiscard]] std::unique_ptr<IEventQueue> CloneEntries() const override {
            auto Copy = std::make_unique<EventQueue<EventType>>();
            Copy->Entries = Entries;
            Copy->WaitedOneTickCount = WaitedOneTickCount;
            return Copy;
        }
        void RestoreEntries(const IEventQueue& Saved) override {
            const auto& Source = static_cast<const EventQueue<EventType>&>(Saved);
            Entries = Source.Entries;
            WaitedOneTickCount = Source.WaitedOneTickCount;
        }
    };
    static void WarnAboutOverruledRequests(const IEventQueue& Requests);
    template <typename EventType>
    EventQueue<EventType>& GetEventQueue() {
        std::unique_ptr<IEventQueue>& Queue = EventQueues[std::type_index(typeid(EventType))];
        if (Queue == nullptr) {
            Queue = std::make_unique<EventQueue<EventType>>();
            auto& ByName = Queue->IsMessage ? MessageQueuesByName : RequestQueuesByName;
            const core::StringId NameId = core::StringId::FromText(Queue->Descriptor->Name);
            PLANA_VERIFY(
                !ByName.contains(NameId),
                "request or message name '{}' is registered under two C++ types: rename one",
                Queue->Descriptor->Name
            );
            ByName.emplace(NameId, Queue.get());
        }
        return static_cast<EventQueue<EventType>&>(*Queue);
    }
    std::unordered_map<std::type_index, std::unique_ptr<IEventQueue>> EventQueues;
    std::unordered_map<core::StringId, IEventQueue*, core::StringIdHasher> RequestQueuesByName;
    std::unordered_map<core::StringId, IEventQueue*, core::StringIdHasher> MessageQueuesByName;

    Commands PendingCommands{*this};
    PrefabLibrary Prefabs;
    mutable u32 IterationLockDepth = 0;
    mutable u64 VisitedEntityCount = 0;

    DebugDrawBuffer DebugDraws;
};

class World::Snapshot {
public:
    Snapshot() = default;
    Snapshot(Snapshot&&) noexcept = default;
    Snapshot& operator=(Snapshot&&) noexcept = default;
    Snapshot(const Snapshot&) = delete;
    Snapshot& operator=(const Snapshot&) = delete;
    ~Snapshot() = default;

private:
    friend class World;

    std::vector<EntitySlot> Slots;
    std::vector<u32> FreeIndices;
    usize AliveCount = 0;
    u64 NextUuidCounter = 0;
    std::unordered_map<core::Uuid, EntityId, core::UuidHasher> UuidToEntity;
    std::vector<std::unique_ptr<IComponentPool>> Pools;
    std::unordered_map<std::type_index, std::shared_ptr<void>> Resources;
    std::unordered_map<std::type_index, std::shared_ptr<const void>> Services;
    std::unordered_map<std::type_index, std::unique_ptr<IEventQueue>> EventQueues;
};

}  // namespace plana::world
