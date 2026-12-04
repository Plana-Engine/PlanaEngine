#pragma once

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

    virtual void* EmplaceDefault(EntityId Entity) = 0;
    [[nodiscard]] virtual bool ValidatePatchJson(
        EntityId Entity,
        const nlohmann::json& Json,
        std::string& OutError,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) const = 0;
    [[nodiscard]] virtual bool PatchOrEmplaceJson(
        EntityId Entity,
        const nlohmann::json& Json,
        std::string& OutError,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) = 0;
    [[nodiscard]] virtual bool SerializeEntityJson(
        EntityId Entity,
        nlohmann::json& OutJson,
        core::FieldFlags RequiredFlag = core::FieldFlags::Serializable
    ) const = 0;
    [[nodiscard]] virtual nlohmann::json SerializeDefaultJson() const = 0;
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneEmpty() const = 0;
    [[nodiscard]] virtual bool Remove(EntityId Entity) = 0;
    virtual void Clear() = 0;

    virtual void LockIteration() noexcept = 0;
    virtual void UnlockIteration() noexcept = 0;
    [[nodiscard]] virtual bool IsIterationLocked() const noexcept = 0;
};

// Cache-friendly paged sparse-set component storage keeping active components tightly packed in a
// contiguous vector while providing O(1) lookup, insertion, and swap-and-pop removal.
template <ReflectableComponent ComponentType>
class ComponentPool final : public IComponentPool {
public:
    static constexpr usize PageSize = 1024;
    static constexpr u32 InvalidDenseIndex = 0xFFFFFFFFu;

    using LifecycleHook = std::function<void(EntityId, ComponentType&)>;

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

    [[nodiscard]] void* GetRaw(EntityId Entity) noexcept override {
        return TryGet(Entity);
    }

    [[nodiscard]] const void* GetRaw(EntityId Entity) const noexcept override {
        return TryGet(Entity);
    }

    [[nodiscard]] std::span<const EntityId> GetDenseEntities() const noexcept override {
        return DenseEntities;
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
            "World::EachDeterministic; defer structural additions outside the loop"
        );

        const auto NewDenseIndex = static_cast<u32>(DenseData.size());
        SetDenseIndex(Entity.Index, NewDenseIndex);
        DenseEntities.push_back(Entity);
        DenseData.emplace_back(std::forward<Args>(InArgs)...);

        ComponentType& Created = DenseData.back();
        if (OnConstructHook) {
            OnConstructHook(Entity, Created);
        }
        return Created;
    }

    void* EmplaceDefault(EntityId Entity) override {
        if (ComponentType* Existing = TryGet(Entity)) {
            return Existing;
        }
        return &EmplaceOrReplace(Entity);
    }

    [[nodiscard]] bool ValidatePatchJson(
        EntityId Entity,
        const nlohmann::json& Json,
        std::string& OutError,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) const override {
        ComponentType Staged = (TryGet(Entity) != nullptr) ? *TryGet(Entity) : ComponentType{};
        return Descriptor.PatchFromJson(&Staged, Json, OutError, RequiredFlag);
    }

    [[nodiscard]] bool PatchOrEmplaceJson(
        EntityId Entity,
        const nlohmann::json& Json,
        std::string& OutError,
        core::FieldFlags RequiredFlag = core::FieldFlags::None
    ) override {
        if (ComponentType* Existing = TryGet(Entity)) {
            ComponentType Copy = *Existing;
            if (!Descriptor.PatchFromJson(&Copy, Json, OutError, RequiredFlag)) {
                return false;
            }
            *Existing = std::move(Copy);
            return true;
        }

        ComponentType Candidate{};
        if (!Descriptor.PatchFromJson(&Candidate, Json, OutError, RequiredFlag)) {
            return false;
        }
        EmplaceOrReplace(Entity, std::move(Candidate));
        return true;
    }

    [[nodiscard]] bool SerializeEntityJson(
        EntityId Entity,
        nlohmann::json& OutJson,
        core::FieldFlags RequiredFlag = core::FieldFlags::Serializable
    ) const override {
        const ComponentType* Existing = TryGet(Entity);
        if (Existing == nullptr) {
            return false;
        }
        OutJson = Descriptor.SerializeToJson(Existing, RequiredFlag);
        return true;
    }

    [[nodiscard]] nlohmann::json SerializeDefaultJson() const override {
        const ComponentType DefaultValue{};
        return Descriptor.SerializeToJson(&DefaultValue);
    }

    [[nodiscard]] std::unique_ptr<IComponentPool> CloneEmpty() const override {
        return std::make_unique<ComponentPool<ComponentType>>(Descriptor);
    }

    [[nodiscard]] bool Remove(EntityId Entity) override {
        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot remove components from a ComponentPool while iterating it in "
            "World::EachDeterministic; defer structural removals outside the loop"
        );
        if (!Entity.IsValid()) {
            return false;
        }
        const u32 DenseIndex = LookupDenseIndex(Entity.Index);
        if (DenseIndex >= DenseEntities.size() || DenseEntities[DenseIndex] != Entity) {
            return false;
        }

        if (OnRemoveHook) {
            OnRemoveHook(Entity, DenseData[DenseIndex]);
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
        PLANA_ASSERT(
            ActiveIterationLocks == 0,
            "Cannot clear a ComponentPool while iterating it in World::EachDeterministic"
        );
        if (OnRemoveHook) {
            for (usize Index = 0; Index < DenseData.size(); ++Index) {
                OnRemoveHook(DenseEntities[Index], DenseData[Index]);
            }
        }
        DenseEntities.clear();
        DenseData.clear();
        SparsePages.clear();
    }

    void LockIteration() noexcept override {
        ++ActiveIterationLocks;
    }
    void UnlockIteration() noexcept override {
        PLANA_ASSERT(ActiveIterationLocks > 0, "Unbalanced ComponentPool::UnlockIteration");
        --ActiveIterationLocks;
    }
    [[nodiscard]] bool IsIterationLocked() const noexcept override {
        return ActiveIterationLocks > 0;
    }

    void SetOnConstruct(LifecycleHook Hook) {
        OnConstructHook = std::move(Hook);
    }
    void SetOnRemove(LifecycleHook Hook) {
        OnRemoveHook = std::move(Hook);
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
    LifecycleHook OnConstructHook;
    LifecycleHook OnRemoveHook;
    u32 ActiveIterationLocks = 0;
};

}  // namespace plana::world
