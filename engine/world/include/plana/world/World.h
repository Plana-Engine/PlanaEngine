#pragma once

#include <algorithm>
#include <functional>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <tuple>
#include <typeindex>
#include <unordered_map>
#include <vector>

#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/ComponentPool.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/Entity.h"

namespace plana::world {

// Instance-owned pragmatic hybrid ECS registry (zero global singletons).
// Supports multiple simultaneous worlds in a single process for multi-instance netcode and tests.
class World {
public:
    using EntityLifecycleCallback = std::function<void(EntityId, const core::Uuid&)>;

    explicit World(u64 InDeterministicSeed = 0x504C414E415F5732ULL);
    ~World() = default;

    World(const World&) = delete;
    World& operator=(const World&) = delete;

    void SetDeterministicSeed(u64 InSeed) noexcept;
    [[nodiscard]] u64 GetDeterministicSeed() const noexcept { return DeterministicSeed; }

    void SetSceneName(std::string_view Name) { SceneName = std::string(Name); }
    [[nodiscard]] const std::string& GetSceneName() const noexcept { return SceneName; }

    // --- Entity Lifecycle ---
    [[nodiscard]] EntityId CreateEntity(std::string_view Name = {}, core::Uuid ExplicitUuid = {});
    bool DestroyEntity(EntityId Entity);
    void Clear();

    [[nodiscard]] bool IsAlive(EntityId Entity) const noexcept;
    [[nodiscard]] usize GetAliveEntityCount() const noexcept { return AliveCount; }

    [[nodiscard]] core::Uuid GetUuid(EntityId Entity) const noexcept;
    [[nodiscard]] EntityId FindEntityByUuid(const core::Uuid& Id) const noexcept;
    [[nodiscard]] EntityId FindEntityByName(std::string_view Name) const noexcept;

    // Returns all alive entities sorted in ascending EntityId order for deterministic processing.
    [[nodiscard]] std::vector<EntityId> GetAliveEntitiesSorted() const;

    // Deferred structural command buffer committed in deterministic EntityId order.
    void QueueDestroyEntity(EntityId Entity);
    void FlushCommands();

    void AddOnEntityCreated(EntityLifecycleCallback Callback);
    void AddOnEntityDestroyed(EntityLifecycleCallback Callback);

    // --- Typed Component Access ---
    template <typename ComponentType>
    ComponentPool<ComponentType>& RegisterComponent(
        const core::TypeDescriptor& Descriptor = ComponentType::DescribeType()) {
        const std::type_index Key(typeid(ComponentType));
        if (const auto Found = PoolsByType.find(Key); Found != PoolsByType.end()) {
            return *static_cast<ComponentPool<ComponentType>*>(Pools[Found->second].get());
        }

        auto PoolPtr = std::make_unique<ComponentPool<ComponentType>>(Descriptor);
        auto* RawPtr = PoolPtr.get();
        const usize PoolIdx = Pools.size();
        Pools.push_back(std::move(PoolPtr));
        PoolsByType.emplace(Key, PoolIdx);
        PoolsByName.emplace(Descriptor.Name, PoolIdx);
        return *RawPtr;
    }

    template <typename ComponentType>
    [[nodiscard]] ComponentPool<ComponentType>* FindPool() noexcept {
        const auto Found = PoolsByType.find(std::type_index(typeid(ComponentType)));
        if (Found == PoolsByType.end()) {
            return nullptr;
        }
        return static_cast<ComponentPool<ComponentType>*>(Pools[Found->second].get());
    }

    template <typename ComponentType>
    [[nodiscard]] const ComponentPool<ComponentType>* FindPool() const noexcept {
        const auto Found = PoolsByType.find(std::type_index(typeid(ComponentType)));
        if (Found == PoolsByType.end()) {
            return nullptr;
        }
        return static_cast<const ComponentPool<ComponentType>*>(Pools[Found->second].get());
    }

    template <typename ComponentType, typename... Args>
    ComponentType& AddOrReplace(EntityId Entity, Args&&... InArgs) {
        PLANA_ASSERT(IsAlive(Entity), "AddOrReplace called on dead or invalid EntityId");
        ComponentPool<ComponentType>& Pool = RegisterComponent<ComponentType>();
        return Pool.EmplaceOrReplace(Entity, std::forward<Args>(InArgs)...);
    }

    template <typename ComponentType>
    [[nodiscard]] bool Has(EntityId Entity) const noexcept {
        const auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr && Pool->Contains(Entity);
    }

    template <typename ComponentType>
    [[nodiscard]] ComponentType* TryGet(EntityId Entity) noexcept {
        auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr ? Pool->TryGet(Entity) : nullptr;
    }

    template <typename ComponentType>
    [[nodiscard]] const ComponentType* TryGet(EntityId Entity) const noexcept {
        const auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr ? Pool->TryGet(Entity) : nullptr;
    }

    template <typename ComponentType>
    bool Remove(EntityId Entity) {
        auto* Pool = FindPool<ComponentType>();
        return Pool != nullptr && Pool->Remove(Entity);
    }

    // Iterates entities possessing all ComponentTypes in deterministic ascending EntityId order.
    template <typename FirstType, typename... RestTypes, typename FuncType>
    void EachDeterministic(FuncType&& Func) {
        auto* LeadPool = FindPool<FirstType>();
        if (LeadPool == nullptr || LeadPool->Size() == 0) {
            return;
        }
        const auto RestPools = std::make_tuple(FindPool<RestTypes>()...);
        bool AnyMissing = false;
        std::apply([&](auto*... Ptr) { ((AnyMissing = AnyMissing || (Ptr == nullptr)), ...); },
                   RestPools);
        if (AnyMissing) {
            return;
        }

        std::vector<EntityId> Candidates;
        const auto Entities = LeadPool->GetDenseEntities();
        Candidates.reserve(Entities.size());
        for (const EntityId Entity : Entities) {
            bool HasAll = true;
            std::apply([&](auto*... Ptr) { ((HasAll = HasAll && Ptr->Contains(Entity)), ...); },
                       RestPools);
            if (HasAll) {
                Candidates.push_back(Entity);
            }
        }

        std::ranges::sort(Candidates);
        for (const EntityId Entity : Candidates) {
            if (!IsAlive(Entity)) {
                continue;
            }
            auto* FirstPtr = LeadPool->TryGet(Entity);
            if (FirstPtr == nullptr) {
                continue;
            }
            std::apply(
                [&](auto*... Ptr) {
                    if (((Ptr->TryGet(Entity) != nullptr) && ...)) {
                        Func(Entity, *FirstPtr, *Ptr->TryGet(Entity)...);
                    }
                },
                RestPools);
        }
    }

    // --- Reflection / Dynamic Agent & Serialization Interface ---
    [[nodiscard]] IComponentPool* FindPoolByName(std::string_view ComponentName) noexcept;
    [[nodiscard]] const IComponentPool* FindPoolByName(
        std::string_view ComponentName) const noexcept;
    [[nodiscard]] std::vector<const core::TypeDescriptor*> GetRegisteredComponents() const;
    void CloneRegisteredComponentsTo(World& Target) const;

    [[nodiscard]] nlohmann::json SerializeEntity(EntityId Entity) const;
    [[nodiscard]] bool ValidateEntityComponentsJson(EntityId Entity,
                                                    const nlohmann::json& ComponentsJson,
                                                    std::string& OutError) const;
    [[nodiscard]] bool ApplyEntityComponentsJson(EntityId Entity,
                                                 const nlohmann::json& ComponentsJson,
                                                 std::string& OutError);
    [[nodiscard]] bool RemoveEntityComponentsByName(EntityId Entity,
                                                    const std::vector<std::string>& ComponentNames,
                                                    std::string& OutError);

    // --- Deterministic Simulation Stages ---
    void StepSimulation(f64 FixedDeltaSeconds, f64 SpeedScale = 1.0);
    void SyncTransforms();

    [[nodiscard]] DebugDrawBuffer& GetDebugDraw() noexcept { return DebugDraws; }
    [[nodiscard]] const DebugDrawBuffer& GetDebugDraw() const noexcept { return DebugDraws; }

    [[nodiscard]] nlohmann::json Inspect() const;

private:
    struct EntitySlot {
        u32 Generation = 1;
        bool Alive = false;
        core::Uuid Id{};
    };

    std::string SceneName = "untitled";
    u64 DeterministicSeed = 0x504C414E415F5732ULL;
    u64 NextUuidCounter = 0;

    std::vector<EntitySlot> Slots;
    std::vector<u32> FreeIndices;
    usize AliveCount = 0;

    std::unordered_map<core::Uuid, EntityId, core::UuidHasher> UuidToEntity;

    std::vector<std::unique_ptr<IComponentPool>> Pools;
    std::unordered_map<std::type_index, usize> PoolsByType;
    std::unordered_map<std::string, usize> PoolsByName;

    std::vector<EntityId> PendingDestroys;
    std::vector<EntityLifecycleCallback> OnCreatedCallbacks;
    std::vector<EntityLifecycleCallback> OnDestroyedCallbacks;

    DebugDrawBuffer DebugDraws;
};

}  // namespace plana::world
