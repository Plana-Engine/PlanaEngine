#pragma once

#include <array>
#include <functional>
#include <memory>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "plana/core/Assert.h"
#include "plana/core/Reflection.h"
#include "plana/world/Entity.h"

namespace plana::world {

class IComponentPool {
public:
    virtual ~IComponentPool() = default;

    [[nodiscard]] virtual const core::TypeDescriptor& GetTypeDescriptor() const noexcept = 0;
    [[nodiscard]] virtual usize Size() const noexcept = 0;
    [[nodiscard]] virtual bool Contains(EntityId Entity) const noexcept = 0;
    [[nodiscard]] virtual void* GetRaw(EntityId Entity) noexcept = 0;
    [[nodiscard]] virtual const void* GetRaw(EntityId Entity) const noexcept = 0;
    [[nodiscard]] virtual std::span<const EntityId> GetDenseEntities() const noexcept = 0;

    virtual void* EmplaceDefault(EntityId Entity) = 0;
    [[nodiscard]] virtual bool ValidatePatchJson(EntityId Entity, const nlohmann::json& Json,
                                                 std::string& OutError) const = 0;
    virtual bool PatchOrEmplaceJson(EntityId Entity, const nlohmann::json& Json,
                                    std::string& OutError) = 0;
    virtual bool SerializeEntityJson(EntityId Entity, nlohmann::json& OutJson) const = 0;
    [[nodiscard]] virtual nlohmann::json SerializeDefaultJson() const = 0;
    [[nodiscard]] virtual std::unique_ptr<IComponentPool> CloneEmpty() const = 0;
    virtual bool Remove(EntityId Entity) = 0;
    virtual void Clear() = 0;
};

// Cache-friendly paged sparse-set component storage keeping active components tightly packed in a
// contiguous vector while providing O(1) lookup, insertion, and swap-and-pop removal.
template <typename ComponentType>
class ComponentPool final : public IComponentPool {
public:
    static constexpr usize PageSize = 1024;
    static constexpr u32 InvalidDenseIndex = 0xFFFFFFFFu;

    using LifecycleHook = std::function<void(EntityId, ComponentType&)>;

    explicit ComponentPool(core::TypeDescriptor InDescriptor)
        : Descriptor(std::move(InDescriptor)) {}

    [[nodiscard]] const core::TypeDescriptor& GetTypeDescriptor() const noexcept override {
        return Descriptor;
    }

    [[nodiscard]] usize Size() const noexcept override { return DenseData.size(); }

    [[nodiscard]] bool Contains(EntityId Entity) const noexcept override {
        if (!Entity.IsValid()) {
            return false;
        }
        const u32 DenseIdx = LookupDenseIndex(Entity.Index);
        return DenseIdx < DenseEntities.size() && DenseEntities[DenseIdx] == Entity;
    }

    [[nodiscard]] ComponentType* TryGet(EntityId Entity) noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const u32 DenseIdx = LookupDenseIndex(Entity.Index);
        if (DenseIdx >= DenseEntities.size() || DenseEntities[DenseIdx] != Entity) {
            return nullptr;
        }
        return &DenseData[DenseIdx];
    }

    [[nodiscard]] const ComponentType* TryGet(EntityId Entity) const noexcept {
        if (!Entity.IsValid()) {
            return nullptr;
        }
        const u32 DenseIdx = LookupDenseIndex(Entity.Index);
        if (DenseIdx >= DenseEntities.size() || DenseEntities[DenseIdx] != Entity) {
            return nullptr;
        }
        return &DenseData[DenseIdx];
    }

    [[nodiscard]] void* GetRaw(EntityId Entity) noexcept override { return TryGet(Entity); }

    [[nodiscard]] const void* GetRaw(EntityId Entity) const noexcept override {
        return TryGet(Entity);
    }

    [[nodiscard]] std::span<const EntityId> GetDenseEntities() const noexcept override {
        return DenseEntities;
    }

    [[nodiscard]] std::span<ComponentType> GetDenseComponents() noexcept { return DenseData; }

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

        const auto NewDenseIdx = static_cast<u32>(DenseData.size());
        SetDenseIndex(Entity.Index, NewDenseIdx);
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

    [[nodiscard]] bool ValidatePatchJson(EntityId Entity, const nlohmann::json& Json,
                                         std::string& OutError) const override {
        ComponentType Staged = (TryGet(Entity) != nullptr) ? *TryGet(Entity) : ComponentType{};
        return Descriptor.PatchFromJson(&Staged, Json, OutError);
    }

    bool PatchOrEmplaceJson(EntityId Entity, const nlohmann::json& Json,
                            std::string& OutError) override {
        if (ComponentType* Existing = TryGet(Entity)) {
            ComponentType Copy = *Existing;
            if (!Descriptor.PatchFromJson(&Copy, Json, OutError)) {
                return false;
            }
            *Existing = std::move(Copy);
            return true;
        }

        ComponentType Candidate{};
        if (!Descriptor.PatchFromJson(&Candidate, Json, OutError)) {
            return false;
        }
        EmplaceOrReplace(Entity, std::move(Candidate));
        return true;
    }

    bool SerializeEntityJson(EntityId Entity, nlohmann::json& OutJson) const override {
        const ComponentType* Existing = TryGet(Entity);
        if (Existing == nullptr) {
            return false;
        }
        OutJson = Descriptor.SerializeToJson(Existing);
        return true;
    }

    [[nodiscard]] nlohmann::json SerializeDefaultJson() const override {
        const ComponentType DefaultValue{};
        return Descriptor.SerializeToJson(&DefaultValue);
    }

    [[nodiscard]] std::unique_ptr<IComponentPool> CloneEmpty() const override {
        return std::make_unique<ComponentPool<ComponentType>>(Descriptor);
    }

    bool Remove(EntityId Entity) override {
        if (!Entity.IsValid()) {
            return false;
        }
        const u32 DenseIdx = LookupDenseIndex(Entity.Index);
        if (DenseIdx >= DenseEntities.size() || DenseEntities[DenseIdx] != Entity) {
            return false;
        }

        if (OnRemoveHook) {
            OnRemoveHook(Entity, DenseData[DenseIdx]);
        }

        const auto LastIdx = static_cast<u32>(DenseData.size() - 1);
        if (DenseIdx != LastIdx) {
            const EntityId MovedEntity = DenseEntities[LastIdx];
            DenseEntities[DenseIdx] = MovedEntity;
            DenseData[DenseIdx] = std::move(DenseData[LastIdx]);
            SetDenseIndex(MovedEntity.Index, DenseIdx);
        }

        DenseEntities.pop_back();
        DenseData.pop_back();
        SetDenseIndex(Entity.Index, InvalidDenseIndex);
        return true;
    }

    void Clear() override {
        if (OnRemoveHook) {
            for (usize Idx = 0; Idx < DenseData.size(); ++Idx) {
                OnRemoveHook(DenseEntities[Idx], DenseData[Idx]);
            }
        }
        DenseEntities.clear();
        DenseData.clear();
        SparsePages.clear();
    }

    void SetOnConstruct(LifecycleHook Hook) { OnConstructHook = std::move(Hook); }
    void SetOnRemove(LifecycleHook Hook) { OnRemoveHook = std::move(Hook); }

private:
    using SparsePage = std::array<u32, PageSize>;

    [[nodiscard]] u32 LookupDenseIndex(u32 EntityIndex) const noexcept {
        const usize PageIdx = static_cast<usize>(EntityIndex) / PageSize;
        const usize SlotIdx = static_cast<usize>(EntityIndex) % PageSize;
        if (PageIdx >= SparsePages.size() || SparsePages[PageIdx] == nullptr) {
            return InvalidDenseIndex;
        }
        return (*SparsePages[PageIdx])[SlotIdx];
    }

    void SetDenseIndex(u32 EntityIndex, u32 DenseIdx) {
        const usize PageIdx = static_cast<usize>(EntityIndex) / PageSize;
        const usize SlotIdx = static_cast<usize>(EntityIndex) % PageSize;
        if (PageIdx >= SparsePages.size()) {
            SparsePages.resize(PageIdx + 1);
        }
        if (SparsePages[PageIdx] == nullptr) {
            auto NewPage = std::make_unique<SparsePage>();
            NewPage->fill(InvalidDenseIndex);
            SparsePages[PageIdx] = std::move(NewPage);
        }
        (*SparsePages[PageIdx])[SlotIdx] = DenseIdx;
    }

    core::TypeDescriptor Descriptor{};
    std::vector<std::unique_ptr<SparsePage>> SparsePages;
    std::vector<EntityId> DenseEntities;
    std::vector<ComponentType> DenseData;
    LifecycleHook OnConstructHook;
    LifecycleHook OnRemoveHook;
};

}  // namespace plana::world
