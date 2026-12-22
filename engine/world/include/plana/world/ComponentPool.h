#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <functional>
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
concept ValueComponent = requires { typename ComponentType::WriteByValue; };

template <typename ComponentType>
using ComponentAccess = std::conditional_t<ValueComponent<ComponentType>, const ComponentType, ComponentType>;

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

    virtual const void* EmplaceDefault(EntityId Entity) = 0;
    [[nodiscard]] virtual core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter = core::FieldFilter::All
    ) const = 0;
    [[nodiscard]] core::Result<void> PatchOrEmplaceJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter = core::FieldFilter::All
    ) {
        return PatchJson(Entity, Json, Filter, nullptr);
    }
    [[nodiscard]] virtual bool SerializeEntityJson(
        EntityId Entity,
        core::Json& OutJson,
        core::FieldFilter Filter = core::FieldFilter::Saved
    ) const = 0;
    [[nodiscard]] virtual core::Json SerializeDefaultJson() const = 0;
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneEmpty() const = 0;
    // A full copy (members, order, values) kept by a World snapshot, and putting such a copy back into this pool.
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneFull() const = 0;
    virtual void RestoreFrom(const IComponentPool& Saved) = 0;
    [[nodiscard]] virtual bool Remove(EntityId Entity) = 0;
    virtual void Clear() = 0;

    virtual void LockIteration() const noexcept = 0;
    virtual void UnlockIteration() const noexcept = 0;

private:
    friend class World;

    [[nodiscard]] virtual u64 GetMembershipRevision() const noexcept = 0;

    [[nodiscard]] virtual core::Result<void> PatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter,
        std::function<void()>* Deferred
    ) = 0;
};

class ComponentEntities {
public:
    [[nodiscard]] std::span<const EntityId> Dense() const noexcept {
        return Values;
    }

    [[nodiscard]] std::span<const EntityId> Ordered() const {
        if (DenseIsOrdered) {
            return Values;
        }
        if (SortedRevision != Revision) {
            Sorted = Values;
            std::ranges::sort(Sorted);
            SortedRevision = Revision;
        }
        return Sorted;
    }

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

    void Append(EntityId Entity) {
        Edit(Values.empty() || (DenseIsOrdered && Values.back() < Entity)).push_back(Entity);
    }

    void RemoveAt(u32 Index) {
        auto& Entries = Edit(Values.size() <= 2 || (DenseIsOrdered && Index + 2u >= Values.size()));
        Entries[Index] = Entries.back();
        Entries.pop_back();
    }

    void Clear() {
        Edit(true).clear();
    }

    // Puts back the members and their order as saved; the revision still moves on, so caches keyed on it refresh.
    void RestoreFrom(const ComponentEntities& Saved) {
        Edit(Saved.DenseIsOrdered) = Saved.Values;
    }

private:
    std::vector<EntityId>& Edit(bool OrderedAfterEdit) noexcept {
        DenseIsOrdered = OrderedAfterEdit;
        ++Revision;
        return Values;
    }

    std::vector<EntityId> Values;
    bool DenseIsOrdered = true;
    u64 Revision = 0;
    mutable std::vector<EntityId> Sorted;
    mutable u64 SortedRevision = 0;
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
        return FindDenseIndex(Entity) != InvalidDenseIndex;
    }

    [[nodiscard]] ComponentAccess<ComponentType>* TryGet(EntityId Entity) noexcept {
        return TryGetStorage(Entity);
    }

    [[nodiscard]] const ComponentType* TryGet(EntityId Entity) const noexcept {
        const u32 Index = FindDenseIndex(Entity);
        return Index != InvalidDenseIndex ? &DenseData[Index] : nullptr;
    }

    [[nodiscard]] bool HasWriteOwner() const noexcept override {
        return OwnedComponent<ComponentType>;
    }

    [[nodiscard]] const void* GetRaw(EntityId Entity) const noexcept override {
        return TryGet(Entity);
    }

    [[nodiscard]] std::span<const EntityId> GetDenseEntities() const noexcept override {
        return Entities.Dense();
    }

    [[nodiscard]] std::span<const EntityId> GetOrderedEntities() const override {
        return Entities.Ordered();
    }

    [[nodiscard]] u64 GetMembershipRevision() const noexcept override {
        return Entities.GetRevision();
    }

    [[nodiscard]] u64 GetRevision() const noexcept
        requires ValueComponent<ComponentType>
    {
        return Entities.GetRevision() + ValueRevision;
    }

    void Set(EntityId Entity, const ComponentType& Value)
        requires ValueComponent<ComponentType>
    {
        auto* Stored = TryGetStorage(Entity);
        PLANA_VERIFY(Stored != nullptr, "entity has no {}", Descriptor.Name);
        Assign(*Stored, Value);
    }

    [[nodiscard]] std::span<const ComponentType> GetDenseComponents() const noexcept {
        return DenseData;
    }

    template <typename... Args>
    ComponentAccess<ComponentType>& EmplaceOrReplace(EntityId Entity, Args&&... InArgs) {
        PLANA_ASSERT(Entity.IsValid(), "Cannot emplace component onto an invalid EntityId");
        if (auto* Existing = TryGetStorage(Entity)) {
            if constexpr (ValueComponent<ComponentType>) {
                Assign(*Existing, ComponentType(std::forward<Args>(InArgs)...));
            } else {
                *Existing = ComponentType(std::forward<Args>(InArgs)...);
            }
            return *Existing;
        }

        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot emplace a new component into a ComponentPool while iterating it in "
            "World::Each; defer structural additions outside the loop"
        );

        const auto NewDenseIndex = static_cast<u32>(DenseData.size());
        SetDenseIndex(Entity.Index, NewDenseIndex);
        Entities.Append(Entity);
        DenseData.emplace_back(std::forward<Args>(InArgs)...);

        return DenseData.back();
    }

    const void* EmplaceDefault(EntityId Entity) override {
        if (const auto* Existing = TryGet(Entity)) {
            return Existing;
        }
        return &EmplaceOrReplace(Entity);
    }

    [[nodiscard]] core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter = core::FieldFilter::All
    ) const override {
        auto Staged = CurrentOrDefault(Entity);
        return Descriptor.PatchFromJson(&Staged, Json, Filter);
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

    [[nodiscard]] std::unique_ptr<IComponentPool> CloneFull() const override {
        auto Copy = std::make_unique<ComponentPool<ComponentType>>(Descriptor);
        Copy->RestoreFrom(*this);
        return Copy;
    }

    void RestoreFrom(const IComponentPool& Saved) override {
        PLANA_ASSERT(Saved.GetCppType() == GetCppType(), "a pool is restored from a copy of the same component");
        PLANA_ASSERT(ActiveIterationLocks == 0, "Cannot restore a ComponentPool while iterating it in World::Each");
        const auto& Source = static_cast<const ComponentPool<ComponentType>&>(Saved);
        Entities.RestoreFrom(Source.Entities);
        DenseData = Source.DenseData;
        SparsePages.clear();
        SparsePages.resize(Source.SparsePages.size());
        for (usize Page = 0; Page < Source.SparsePages.size(); ++Page) {
            if (Source.SparsePages[Page] != nullptr) {
                SparsePages[Page] = std::make_unique<SparsePage>(*Source.SparsePages[Page]);
            }
        }
        ++ValueRevision;
    }

    [[nodiscard]] bool Remove(EntityId Entity) override {
        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot remove components from a ComponentPool while iterating it in "
            "World::Each; defer structural removals outside the loop"
        );
        const u32 DenseIndex = FindDenseIndex(Entity);
        if (DenseIndex == InvalidDenseIndex) {
            return false;
        }

        const auto LastIndex = static_cast<u32>(DenseData.size() - 1);
        if (DenseIndex != LastIndex) {
            SetDenseIndex(Entities.Dense()[LastIndex].Index, DenseIndex);
            DenseData[DenseIndex] = std::move(DenseData[LastIndex]);
        }
        Entities.RemoveAt(DenseIndex);
        DenseData.pop_back();
        SetDenseIndex(Entity.Index, InvalidDenseIndex);
        return true;
    }

    void Clear() override {
        PLANA_ASSERT(ActiveIterationLocks == 0, "Cannot clear a ComponentPool while iterating it in World::Each");
        Entities.Clear();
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
    [[nodiscard]] ComponentType CurrentOrDefault(EntityId Entity) const {
        const auto* Existing = TryGet(Entity);
        return Existing != nullptr ? *Existing : ComponentType{};
    }

    [[nodiscard]] core::Result<void> PatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter,
        std::function<void()>* Deferred
    ) override {
        auto Patched = CurrentOrDefault(Entity);
        if (auto Written = Descriptor.PatchFromJson(&Patched, Json, Filter); !Written) {
            return Written;
        }
        if (Deferred == nullptr) {
            EmplaceOrReplace(Entity, std::move(Patched));
        } else {
            *Deferred = [this, Entity, Value = std::move(Patched)]() mutable {
                EmplaceOrReplace(Entity, std::move(Value));
            };
        }
        return {};
    }

    void Assign(ComponentType& Stored, const ComponentType& Value)
        requires ValueComponent<ComponentType>
    {
        if (Stored != Value) {
            Stored = Value;
            ++ValueRevision;
        }
    }

    [[nodiscard]] ComponentType* TryGetStorage(EntityId Entity) noexcept {
        const u32 Index = FindDenseIndex(Entity);
        return Index != InvalidDenseIndex ? &DenseData[Index] : nullptr;
    }

    using SparsePage = std::array<u32, PageSize>;

    [[nodiscard]] u32 FindDenseIndex(EntityId Entity) const noexcept {
        if (!Entity.IsValid()) {
            return InvalidDenseIndex;
        }
        const u32 EntityIndex = Entity.Index;
        const usize PageIndex = static_cast<usize>(EntityIndex) / PageSize;
        const usize SlotIndex = static_cast<usize>(EntityIndex) % PageSize;
        if (PageIndex >= SparsePages.size() || SparsePages[PageIndex] == nullptr) {
            return InvalidDenseIndex;
        }
        const u32 Index = (*SparsePages[PageIndex])[SlotIndex];
        const auto Dense = Entities.Dense();
        return Index < Dense.size() && Dense[Index] == Entity ? Index : InvalidDenseIndex;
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
    ComponentEntities Entities;
    u64 ValueRevision = 0;
    std::vector<ComponentType> DenseData;
    mutable u32 ActiveIterationLocks = 0;
};

}  // namespace plana::world
