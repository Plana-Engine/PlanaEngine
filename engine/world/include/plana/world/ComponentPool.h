#pragma once

#include <algorithm>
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
#include "plana/core/StringId.h"
#include "plana/world/Entity.h"

namespace plana::world {

template <typename ComponentType>
concept ReflectableComponent = std::is_class_v<ComponentType> && !std::is_const_v<ComponentType> &&
    !std::is_volatile_v<ComponentType> && std::default_initializable<ComponentType> &&
    std::copy_constructible<ComponentType> && std::is_copy_assignable_v<ComponentType> &&
    std::move_constructible<ComponentType> && std::is_move_assignable_v<ComponentType> && requires {
        { ComponentType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

template <typename ComponentType>
concept OwnedComponent = requires { typename ComponentType::WriteKey; };

template <typename ComponentType>
concept AuthoringOnlyComponent = requires { typename ComponentType::AuthoringOnly; };

template <typename ComponentType>
concept RuntimeComponent = OwnedComponent<ComponentType> && requires { typename ComponentType::RuntimeOf; } &&
    ReflectableComponent<typename ComponentType::RuntimeOf>;

template <typename ComponentType, typename KeyType>
concept WritableWithKey = !OwnedComponent<ComponentType> || std::same_as<typename ComponentType::WriteKey, KeyType>;

template <typename RequestType>
concept ReflectableRequest = std::is_class_v<RequestType> && !std::is_const_v<RequestType> &&
    !std::is_volatile_v<RequestType> && std::default_initializable<RequestType> && std::movable<RequestType> &&
    !requires { typename RequestType::IsMessage; } && requires {
        { RequestType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// A component type's key in every World: its descriptor name as a StringId. The key is a value, not the address of
// a per-type static, so code in a game DLL and the engine agree on it (Windows gives each DLL its own copy of a static
// inside a header template). The static below is such a copy, but every copy holds the same value.
template <ReflectableComponent ComponentType>
[[nodiscard]] core::StringId ComponentNameId() noexcept {
    static const core::StringId Id = core::StringId::FromText(ComponentType::DescribeType().Name);
    return Id;
}

class IComponentPool {
public:
    virtual ~IComponentPool() = default;

    [[nodiscard]] virtual std::type_index GetCppType() const noexcept = 0;
    [[nodiscard]] virtual const core::TypeDescriptor& GetTypeDescriptor() const noexcept = 0;
    [[nodiscard]] virtual usize Size() const noexcept = 0;
    [[nodiscard]] virtual bool Contains(EntityId Entity) const noexcept = 0;
    [[nodiscard]] virtual const void* GetRaw(EntityId Entity) const noexcept = 0;
    [[nodiscard]] virtual std::span<const EntityId> GetDenseEntities() const noexcept = 0;
    [[nodiscard]] virtual bool HasWriteOwner() const noexcept = 0;

    [[nodiscard]] virtual std::span<const EntityId> GetOrderedEntities() const = 0;

    virtual void* EmplaceDefault(EntityId Entity) = 0;
    [[nodiscard]] virtual core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter = core::FieldFilter::All
    ) const = 0;
    [[nodiscard]] virtual core::Result<void> PatchOrEmplaceJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter = core::FieldFilter::All
    ) = 0;
    [[nodiscard]] virtual bool SerializeEntityJson(
        EntityId Entity,
        core::Json& OutJson,
        core::FieldFilter Filter = core::FieldFilter::Saved
    ) const = 0;
    [[nodiscard]] virtual core::Json SerializeDefaultJson() const = 0;
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneEmpty() const = 0;
    [[nodiscard]] virtual bool Remove(EntityId Entity) = 0;
    virtual void Clear() = 0;

    virtual void LockIteration() const noexcept = 0;
    virtual void UnlockIteration() const noexcept = 0;
};

template <ReflectableComponent ComponentType>
class ComponentPool final : public IComponentPool {
public:
    static constexpr usize PageSize = 1024;
    static constexpr u32 InvalidDenseIndex = 0xFFFFFFFFu;

    explicit ComponentPool(core::TypeDescriptor InDescriptor)
        : Descriptor(std::move(InDescriptor)) {}

    [[nodiscard]] std::type_index GetCppType() const noexcept override {
        return typeid(ComponentType);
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

    [[nodiscard]] ComponentType* TryGet(EntityId Entity) noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const u32 DenseIndex = LookupDenseIndex(Entity.Index);
        if (DenseIndex >= DenseEntities.size() || DenseEntities[DenseIndex] != Entity) {
            return nullptr;
        }
        return &DenseData[DenseIndex];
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

    [[nodiscard]] const void* GetRaw(EntityId Entity) const noexcept override {
        return TryGet(Entity);
    }

    [[nodiscard]] std::span<const EntityId> GetDenseEntities() const noexcept override {
        return DenseEntities;
    }

    [[nodiscard]] std::span<const EntityId> GetOrderedEntities() const override {
        if (InEntityOrder) {
            return DenseEntities;
        }
        if (OrderedEntities.empty()) {
            OrderedEntities = DenseEntities;
            std::ranges::sort(OrderedEntities);
        }
        return OrderedEntities;
    }

    [[nodiscard]] std::span<ComponentType> GetDenseComponents() noexcept {
        return DenseData;
    }

    [[nodiscard]] std::span<const ComponentType> GetDenseComponents() const noexcept {
        return DenseData;
    }

    template <typename... Args>
    ComponentType& EmplaceOrReplace(EntityId Entity, Args&&... InArgs) {
        PLANA_ASSERT(Entity.IsValid(), "Cannot emplace component onto an invalid EntityId");
        if (ComponentType* Existing = TryGet(Entity)) {
            *Existing = ComponentType(std::forward<Args>(InArgs)...);
            return *Existing;
        }

        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot emplace a new component into a ComponentPool while iterating it in "
            "World::Each; defer structural additions outside the loop"
        );

        const auto NewDenseIndex = static_cast<u32>(DenseData.size());
        SetDenseIndex(Entity.Index, NewDenseIndex);
        OrderedEntities.clear();
        InEntityOrder = InEntityOrder && (DenseEntities.empty() || DenseEntities.back() < Entity);
        DenseEntities.push_back(Entity);
        DenseData.emplace_back(std::forward<Args>(InArgs)...);

        return DenseData.back();
    }

    void* EmplaceDefault(EntityId Entity) override {
        if (ComponentType* Existing = TryGet(Entity)) {
            return Existing;
        }
        return &EmplaceOrReplace(Entity);
    }

    [[nodiscard]] core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter = core::FieldFilter::All
    ) const override {
        ComponentType Staged = (TryGet(Entity) != nullptr) ? *TryGet(Entity) : ComponentType{};
        return Descriptor.PatchFromJson(&Staged, Json, Filter);
    }

    [[nodiscard]] core::Result<void> PatchOrEmplaceJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter = core::FieldFilter::All
    ) override {
        ComponentType* Existing = TryGet(Entity);
        ComponentType Patched = Existing != nullptr ? *Existing : ComponentType{};
        if (core::Result<void> Written = Descriptor.PatchFromJson(&Patched, Json, Filter); !Written) {
            return Written;
        }
        if (Existing != nullptr) {
            *Existing = std::move(Patched);
        } else {
            EmplaceOrReplace(Entity, std::move(Patched));
        }
        return {};
    }

    [[nodiscard]] bool SerializeEntityJson(
        EntityId Entity,
        core::Json& OutJson,
        core::FieldFilter Filter = core::FieldFilter::Saved
    ) const override {
        const ComponentType* Existing = TryGet(Entity);
        if (Existing == nullptr) {
            return false;
        }
        OutJson = Descriptor.ToJson(Existing, Filter);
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

        const auto LastIndex = static_cast<u32>(DenseData.size() - 1);
        if (DenseIndex != LastIndex) {
            const EntityId MovedEntity = DenseEntities[LastIndex];
            InEntityOrder = InEntityOrder && DenseIndex + 1u == LastIndex;
            DenseEntities[DenseIndex] = MovedEntity;
            DenseData[DenseIndex] = std::move(DenseData[LastIndex]);
            SetDenseIndex(MovedEntity.Index, DenseIndex);
        }

        OrderedEntities.clear();
        DenseEntities.pop_back();
        InEntityOrder = InEntityOrder || DenseEntities.size() < 2;
        DenseData.pop_back();
        SetDenseIndex(Entity.Index, InvalidDenseIndex);
        return true;
    }

    void Clear() override {
        PLANA_ASSERT(ActiveIterationLocks == 0, "Cannot clear a ComponentPool while iterating it in World::Each");
        OrderedEntities.clear();
        DenseEntities.clear();
        InEntityOrder = true;
        DenseData.clear();
        SparsePages.clear();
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
    mutable std::vector<EntityId> OrderedEntities;
    bool InEntityOrder = true;
    mutable u32 ActiveIterationLocks = 0;
};

}  // namespace plana::world
