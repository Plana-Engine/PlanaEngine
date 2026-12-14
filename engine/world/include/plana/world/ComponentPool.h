#pragma once

#include <array>
#include <concepts>
#include <memory>
#include <span>
#include <string>
#include <type_traits>
#include <typeindex>
#include <utility>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/world/Entity.h"

namespace plana::world {

// Compile-time contract enforced on every ECS component registered in World:
// - Must be a non-const/volatile value struct/class (never a pointer or reference)
// - Must be default-constructible, copyable, and movable so transactional rollback, cloning, and
//   hot-reload default restoration are guaranteed at compile time
// - Must expose `static const core::TypeDescriptor& DescribeType()`
template <typename ComponentType>
concept ReflectableComponent = std::is_class_v<ComponentType> && !std::is_const_v<ComponentType> &&
    !std::is_volatile_v<ComponentType> && std::default_initializable<ComponentType> &&
    std::copy_constructible<ComponentType> && std::is_copy_assignable_v<ComponentType> &&
    std::move_constructible<ComponentType> && std::is_move_assignable_v<ComponentType> && requires {
        { ComponentType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// A component that is engine state of one module (AGENTS.md rule `write-owner`) declares `using WriteKey =
// <Module>WriteKey;`. The owner module defines that key type only in its src/ folder, and World hands out a writable
// component only to a caller passing the key, so code elsewhere reads it (const) and commands it with a request.
template <typename ComponentType>
concept OwnedComponent = requires { typename ComponentType::WriteKey; };

// Data only people and agents use to find and sort entities while authoring (the Tag component): it declares `using
// AuthoringOnly = std::true_type;`, and a game system cannot declare it (GameWorld), so game rules never depend on it.
template <typename ComponentType>
concept AuthoringOnlyComponent = requires { typename ComponentType::AuthoringOnly; };

// Engine state computed for a game component (AGENTS.md rule `write-owner`): it declares `using RuntimeOf =
// <Name>Component;` next to its WriteKey, so the pair is checked at compile time wherever the runtime component is
// matched or looked up.
template <typename ComponentType>
concept RuntimeComponent = OwnedComponent<ComponentType> && requires { typename ComponentType::RuntimeOf; } &&
    ReflectableComponent<typename ComponentType::RuntimeOf>;

// True when a caller holding KeyType may write ComponentType: it is not owned, or KeyType is its owner's key.
template <typename ComponentType, typename KeyType>
concept WritableWithKey = !OwnedComponent<ComponentType> || std::same_as<typename ComponentType::WriteKey, KeyType>;

// Contract on every World request type (World::SendRequest): a movable value struct that exposes
// `static const core::TypeDescriptor& DescribeType()`, so agents and DevTools can send it by name. A message type
// (plana/world/Message.h) is not a request.
template <typename RequestType>
concept ReflectableRequest = std::is_class_v<RequestType> && !std::is_const_v<RequestType> &&
    !std::is_volatile_v<RequestType> && std::default_initializable<RequestType> && std::movable<RequestType> &&
    !requires { typename RequestType::IsMessage; } && requires {
        { RequestType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// A component whose pool keeps an index over its values (ChildOf: World::ChildrenOf) declares `using Index = <Type>;`,
// a type with Add(EntityId, const Component&), Replace(EntityId, const Component& Old, const Component& New) and
// Remove(EntityId, const Component&). Its pool, World and the system views hand it out only const, so it changes only
// by being replaced or removed (AddOrReplace, Remove, Commands, JSON patches, despawn, Clear), and every one of those
// goes through the pool, which updates the index: the index cannot miss a change.
template <typename ComponentType>
concept IndexedComponent = requires { typename ComponentType::Index; };

struct NoComponentIndex {};
template <typename ComponentType>
struct ComponentIndexOf {
    using Type = NoComponentIndex;
};
template <IndexedComponent ComponentType>
struct ComponentIndexOf<ComponentType> {
    using Type = typename ComponentType::Index;
};

class IComponentPool {
public:
    virtual ~IComponentPool() = default;

    [[nodiscard]] virtual std::type_index GetTypeIndex() const noexcept = 0;
    [[nodiscard]] virtual const core::TypeDescriptor& GetTypeDescriptor() const noexcept = 0;
    [[nodiscard]] virtual usize Size() const noexcept = 0;
    [[nodiscard]] virtual bool Contains(EntityId Entity) const noexcept = 0;
    [[nodiscard]] virtual void* GetRaw(EntityId Entity) noexcept = 0;
    [[nodiscard]] virtual const void* GetRaw(EntityId Entity) const noexcept = 0;
    [[nodiscard]] virtual std::span<const EntityId> GetDenseEntities() const noexcept = 0;
    // True for an OwnedComponent: only its owner module changes it, so name-based writes (agent patches, scene loads)
    // refuse it.
    [[nodiscard]] virtual bool HasWriteOwner() const noexcept = 0;

    // Adds the component with default values unless the entity has it.
    virtual void EmplaceDefault(EntityId Entity) = 0;
    [[nodiscard]] virtual core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) const = 0;
    [[nodiscard]] virtual core::Result<void> PatchOrEmplaceJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) = 0;
    [[nodiscard]] virtual bool SerializeEntityJson(
        EntityId Entity,
        core::Json& OutJson,
        core::FieldFlags RequiredFlag = core::FieldFlags::Serializable
    ) const = 0;
    [[nodiscard]] virtual core::Json SerializeDefaultJson() const = 0;
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneEmpty() const = 0;
    [[nodiscard]] virtual bool Remove(EntityId Entity) = 0;
    virtual void Clear() = 0;

    // Const so a read-only World::Each can lock too; the lock count is not component data.
    virtual void LockIteration() const noexcept = 0;
    virtual void UnlockIteration() const noexcept = 0;
};

// Cache-friendly paged sparse-set component storage keeping active components tightly packed in a
// contiguous vector while providing O(1) lookup, insertion, and swap-and-pop removal.
template <ReflectableComponent ComponentType>
class ComponentPool final : public IComponentPool {
public:
    static constexpr usize PageSize = 1024;
    static constexpr u32 InvalidDenseIndex = 0xFFFFFFFFu;

    explicit ComponentPool(core::TypeDescriptor InDescriptor)
        : Descriptor(std::move(InDescriptor)) {}

    [[nodiscard]] std::type_index GetTypeIndex() const noexcept override {
        return std::type_index(typeid(ComponentType));
    }

    [[nodiscard]] const core::TypeDescriptor& GetTypeDescriptor() const noexcept override {
        return Descriptor;
    }

    [[nodiscard]] usize Size() const noexcept override {
        return DenseData.size();
    }

    [[nodiscard]] bool Contains(EntityId Entity) const noexcept override {
        if (!Entity.IsValid()) {
            return false;
        }
        const u32 DenseIndex = LookupDenseIndex(Entity.Index);
        return DenseIndex < DenseEntities.size() && DenseEntities[DenseIndex] == Entity;
    }

    [[nodiscard]] ComponentType* TryGet(EntityId Entity) noexcept
        requires(!IndexedComponent<ComponentType>)
    {
        return FindMutable(Entity);
    }

    [[nodiscard]] const ComponentType* TryGet(EntityId Entity) const noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const u32 DenseIndex = LookupDenseIndex(Entity.Index);
        if (DenseIndex >= DenseEntities.size() || DenseEntities[DenseIndex] != Entity) {
            return nullptr;
        }
        return &DenseData[DenseIndex];
    }

    [[nodiscard]] bool HasWriteOwner() const noexcept override {
        return OwnedComponent<ComponentType>;
    }

    // nullptr for an IndexedComponent, which is only replaced whole.
    [[nodiscard]] void* GetRaw(EntityId Entity) noexcept override {
        return IndexedComponent<ComponentType> ? nullptr : FindMutable(Entity);
    }

    [[nodiscard]] const void* GetRaw(EntityId Entity) const noexcept override {
        return TryGet(Entity);
    }

    [[nodiscard]] std::span<const EntityId> GetDenseEntities() const noexcept override {
        return DenseEntities;
    }

    [[nodiscard]] std::span<ComponentType> GetDenseComponents() noexcept
        requires(!IndexedComponent<ComponentType>)
    {
        return DenseData;
    }

    [[nodiscard]] const typename ComponentIndexOf<ComponentType>::Type& GetIndex() const noexcept
        requires IndexedComponent<ComponentType>
    {
        return Index;
    }

    [[nodiscard]] std::span<const ComponentType> GetDenseComponents() const noexcept {
        return DenseData;
    }

    template <typename... Args>
    std::conditional_t<IndexedComponent<ComponentType>, const ComponentType&, ComponentType&> EmplaceOrReplace(
        EntityId Entity,
        Args&&... InArgs
    ) {
        PLANA_ASSERT(Entity.IsValid(), "Cannot emplace component onto an invalid EntityId");
        if (ComponentType* Existing = FindMutable(Entity)) {
            ComponentType Value(std::forward<Args>(InArgs)...);
            if constexpr (IndexedComponent<ComponentType>) {
                Index.Replace(Entity, *Existing, Value);
            }
            *Existing = std::move(Value);
            return *Existing;
        }

        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot emplace a new component into a ComponentPool while iterating it in "
            "World::Each; defer structural additions outside the loop"
        );

        const auto NewDenseIndex = static_cast<u32>(DenseData.size());
        SetDenseIndex(Entity.Index, NewDenseIndex);
        DenseEntities.push_back(Entity);
        DenseData.emplace_back(std::forward<Args>(InArgs)...);
        if constexpr (IndexedComponent<ComponentType>) {
            Index.Add(Entity, DenseData.back());
        }
        return DenseData.back();
    }

    void EmplaceDefault(EntityId Entity) override {
        if (!Contains(Entity)) {
            (void)EmplaceOrReplace(Entity);
        }
    }

    [[nodiscard]] core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) const override {
        ComponentType Staged = (TryGet(Entity) != nullptr) ? *TryGet(Entity) : ComponentType{};
        return Descriptor.PatchFromJson(&Staged, Json, RequiredFlag);
    }

    [[nodiscard]] core::Result<void> PatchOrEmplaceJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) override {
        const ComponentType* Existing = std::as_const(*this).TryGet(Entity);
        ComponentType Patched = Existing != nullptr ? *Existing : ComponentType{};
        if (core::Result<void> Written = Descriptor.PatchFromJson(&Patched, Json, RequiredFlag); !Written) {
            return Written;
        }
        (void)EmplaceOrReplace(Entity, std::move(Patched));
        return {};
    }

    [[nodiscard]] bool SerializeEntityJson(
        EntityId Entity,
        core::Json& OutJson,
        core::FieldFlags RequiredFlag = core::FieldFlags::Serializable
    ) const override {
        const ComponentType* Existing = TryGet(Entity);
        if (Existing == nullptr) {
            return false;
        }
        OutJson = Descriptor.ToJson(Existing, RequiredFlag);
        return true;
    }

    [[nodiscard]] core::Json SerializeDefaultJson() const override {
        const ComponentType DefaultValue{};
        return Descriptor.ToJson(&DefaultValue);
    }

    [[nodiscard]] std::unique_ptr<IComponentPool> CloneEmpty() const override {
        return std::make_unique<ComponentPool<ComponentType>>(Descriptor);
    }

    [[nodiscard]] bool Remove(EntityId Entity) override {
        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot remove components from a ComponentPool while iterating it in "
            "World::Each; defer structural removals outside the loop"
        );
        if (!Entity.IsValid()) {
            return false;
        }
        const u32 DenseIndex = LookupDenseIndex(Entity.Index);
        if (DenseIndex >= DenseEntities.size() || DenseEntities[DenseIndex] != Entity) {
            return false;
        }
        if constexpr (IndexedComponent<ComponentType>) {
            Index.Remove(Entity, DenseData[DenseIndex]);
        }

        const auto LastIndex = static_cast<u32>(DenseData.size() - 1);
        if (DenseIndex != LastIndex) {
            const EntityId MovedEntity = DenseEntities[LastIndex];
            DenseEntities[DenseIndex] = MovedEntity;
            DenseData[DenseIndex] = std::move(DenseData[LastIndex]);
            SetDenseIndex(MovedEntity.Index, DenseIndex);
        }

        DenseEntities.pop_back();
        DenseData.pop_back();
        SetDenseIndex(Entity.Index, InvalidDenseIndex);
        return true;
    }

    void Clear() override {
        PLANA_ASSERT(ActiveIterationLocks == 0, "Cannot clear a ComponentPool while iterating it in World::Each");
        DenseEntities.clear();
        DenseData.clear();
        SparsePages.clear();
        Index = {};
    }

    void LockIteration() const noexcept override {
        ++ActiveIterationLocks;
    }
    void UnlockIteration() const noexcept override {
        PLANA_ASSERT(ActiveIterationLocks > 0, "Unbalanced ComponentPool::UnlockIteration");
        --ActiveIterationLocks;
    }

private:
    using SparsePage = std::array<u32, PageSize>;

    [[nodiscard]] ComponentType* FindMutable(EntityId Entity) noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const u32 DenseIndex = LookupDenseIndex(Entity.Index);
        if (DenseIndex >= DenseEntities.size() || DenseEntities[DenseIndex] != Entity) {
            return nullptr;
        }
        return &DenseData[DenseIndex];
    }

    [[nodiscard]] u32 LookupDenseIndex(u32 EntityIndex) const noexcept {
        const usize PageIndex = static_cast<usize>(EntityIndex) / PageSize;
        const usize SlotIndex = static_cast<usize>(EntityIndex) % PageSize;
        if (PageIndex >= SparsePages.size() || SparsePages[PageIndex] == nullptr) {
            return InvalidDenseIndex;
        }
        return (*SparsePages[PageIndex])[SlotIndex];
    }

    void SetDenseIndex(u32 EntityIndex, u32 DenseIndex) {
        const usize PageIndex = static_cast<usize>(EntityIndex) / PageSize;
        const usize SlotIndex = static_cast<usize>(EntityIndex) % PageSize;
        if (PageIndex >= SparsePages.size()) {
            SparsePages.resize(PageIndex + 1);
        }
        if (SparsePages[PageIndex] == nullptr) {
            auto NewPage = std::make_unique<SparsePage>();
            NewPage->fill(InvalidDenseIndex);
            SparsePages[PageIndex] = std::move(NewPage);
        }
        (*SparsePages[PageIndex])[SlotIndex] = DenseIndex;
    }

    core::TypeDescriptor Descriptor{};
    std::vector<std::unique_ptr<SparsePage>> SparsePages;
    std::vector<EntityId> DenseEntities;
    std::vector<ComponentType> DenseData;
    typename ComponentIndexOf<ComponentType>::Type Index{};
    mutable u32 ActiveIterationLocks = 0;
};

}  // namespace plana::world
