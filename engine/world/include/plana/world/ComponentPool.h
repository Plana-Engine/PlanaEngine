#pragma once

#include <algorithm>
#include <array>
#include <concepts>
#include <functional>
#include <memory>
#include <optional>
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
    !std::is_volatile_v<RequestType> && std::default_initializable<RequestType> && std::copyable<RequestType> &&
    !requires { typename RequestType::IsMessage; } && requires {
        { RequestType::DescribeType() } -> std::same_as<const core::TypeDescriptor&>;
    };

// The same small number for a name in every World of the process, so that a World finds a pool without hashing.
// It is made from the name because a C++ type of a game library is gone when the library is unloaded.
[[nodiscard]] usize FindOrAssignNameNumber(core::StringId ComponentName);

template <ReflectableComponent ComponentType>
[[nodiscard]] usize NameNumberOf() {
    static const usize Number = FindOrAssignNameNumber(core::StringId::FromText(ComponentType::DescribeType().Name));
    return Number;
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
    // Whether a person or an agent may add, change and remove it on an entity.
    [[nodiscard]] bool IsEditable() const noexcept {
        return !HasWriteOwner() && !GetTypeDescriptor().FixedAtSpawn;
    }

    [[nodiscard]] virtual std::span<const EntityId> GetOrderedEntities() const = 0;

    virtual void AddDefaultIfMissing(EntityId Entity) = 0;
    [[nodiscard]] virtual core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter
    ) const = 0;
    [[nodiscard]] virtual std::optional<core::Json> SerializeEntityJson(
        EntityId Entity,
        core::FieldFilter Filter
    ) const = 0;
    [[nodiscard]] virtual core::Json SerializeDefaultJson() const = 0;
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneEmpty() const = 0;
    // A full copy (members, order, values) kept by a World snapshot, and putting such a copy back into this pool.
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneFull() const = 0;
    virtual void RestoreFrom(const IComponentPool& Saved) = 0;
    virtual void Remove(EntityId Entity) = 0;
    virtual void Clear() = 0;

    virtual void LockIteration() const noexcept = 0;
    virtual void UnlockIteration() const noexcept = 0;

private:
    friend class World;

    [[nodiscard]] virtual u64 GetMembershipRevision() const noexcept = 0;

    // Edits a copy, of the defaults if the entity has no such component yet, and stores it if Edit returns true.
    [[nodiscard]] virtual bool EditRaw(EntityId Entity, const std::function<bool(void*)>& Edit) = 0;

    // Checks the patch now and returns the write, so that a patch of several components changes all of them or none.
    [[nodiscard]] virtual core::Result<std::function<void()>> MakePatchWriter(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter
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
        DenseIsOrdered = Values.empty() || (DenseIsOrdered && Values.back() < Entity);
        Values.push_back(Entity);
        ++Revision;
    }

    void RemoveAt(u32 Index) {
        DenseIsOrdered = Values.size() <= 2 || (DenseIsOrdered && Index + 2u >= Values.size());
        Values[Index] = Values.back();
        Values.pop_back();
        ++Revision;
    }

    void Clear() {
        Values.clear();
        DenseIsOrdered = true;
        ++Revision;
    }

    // Puts back the members and their order as saved; the revision still moves on, so caches keyed on it refresh.
    void RestoreFrom(const ComponentEntities& Saved) {
        Values = Saved.Values;
        DenseIsOrdered = Saved.DenseIsOrdered;
        ++Revision;
    }

private:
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

    [[nodiscard]] bool Set(EntityId Entity, const ComponentType& Value)
        requires ValueComponent<ComponentType>
    {
        auto* Stored = TryGetStorage(Entity);
        if (Stored == nullptr) {
            return false;
        }
        Assign(*Stored, Value);
        return true;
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

    void AddDefaultIfMissing(EntityId Entity) override {
        if (!Contains(Entity)) {
            EmplaceOrReplace(Entity);
        }
    }

    [[nodiscard]] core::Result<void> ValidatePatchJson(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter
    ) const override {
        auto Staged = CurrentOrDefault(Entity);
        return Descriptor.PatchFromJson(&Staged, Json, Filter);
    }

    [[nodiscard]] std::optional<core::Json> SerializeEntityJson(
        EntityId Entity,
        core::FieldFilter Filter
    ) const override {
        const ComponentType* Existing = TryGet(Entity);
        return Existing != nullptr ? std::optional(Descriptor.ToJson(Existing, Filter)) : std::nullopt;
    }

    [[nodiscard]] core::Json SerializeDefaultJson() const override {
        const ComponentType DefaultValue{};
        return Descriptor.ToJson(&DefaultValue, core::FieldFilter::Saved);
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
        for (const std::unique_ptr<SparsePage>& Page : Source.SparsePages) {
            SparsePages.push_back(Page != nullptr ? std::make_unique<SparsePage>(*Page) : nullptr);
        }
        ++ValueRevision;
    }

    void Remove(EntityId Entity) override {
        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot remove components from a ComponentPool while iterating it in "
            "World::Each; defer structural removals outside the loop"
        );
        const u32 DenseIndex = FindDenseIndex(Entity);
        if (DenseIndex == InvalidDenseIndex) {
            return;
        }

        const auto LastIndex = static_cast<u32>(DenseData.size() - 1);
        if (DenseIndex != LastIndex) {
            SetDenseIndex(Entities.Dense()[LastIndex].Index, DenseIndex);
            DenseData[DenseIndex] = std::move(DenseData[LastIndex]);
        }
        Entities.RemoveAt(DenseIndex);
        DenseData.pop_back();
        SetDenseIndex(Entity.Index, InvalidDenseIndex);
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

    [[nodiscard]] core::Result<std::function<void()>> MakePatchWriter(
        EntityId Entity,
        const core::Json& Json,
        core::FieldFilter Filter
    ) override {
        auto Patched = CurrentOrDefault(Entity);
        if (core::Result<void> Checked = Descriptor.PatchFromJson(&Patched, Json, Filter); !Checked) {
            return core::Fail(std::move(Checked).error());
        }
        return std::function<void()>([this, Entity, Value = std::move(Patched)]() mutable {
            EmplaceOrReplace(Entity, std::move(Value));
        });
    }

    [[nodiscard]] bool EditRaw(EntityId Entity, const std::function<bool(void*)>& Edit) override {
        auto Edited = CurrentOrDefault(Entity);
        if (!Edit(&Edited)) {
            return false;
        }
        EmplaceOrReplace(Entity, std::move(Edited));
        return true;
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
