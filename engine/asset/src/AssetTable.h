#pragma once

// Private to plana::asset: the generational, reference-counted slot cache behind every asset kind
// (mesh, texture, material, skeleton, animation). AssetManager owns one table per kind and guards
// all of them with its table mutex; the table itself does no locking.

#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::asset {

template <typename DataType, typename HandleType>
class AssetTable {
public:
    using DataPtr = std::shared_ptr<const DataType>;

    // Looks `Key` up and, if it names a live slot, takes one reference on it. When `AliasKey` is
    // non-empty the hit is also recorded under that key. Returns an invalid handle on a miss.
    [[nodiscard]] HandleType Acquire(const std::string& Key, const std::string& AliasKey = {}) {
        const auto Found = ByKey.find(Key);
        if (Found == ByKey.end()) {
            return {};
        }
        const HandleType Handle = Found->second;
        Slot* Live = FindLive(Handle);
        if (Live == nullptr) {
            return {};
        }
        ++Live->RefCount;
        if (!AliasKey.empty()) {
            ByKey[AliasKey] = Handle;
        }
        return Handle;
    }

    // Allocates a slot in the Loading state holding one reference, reachable through `Key` and
    // (when non-empty) `CookedPath`.
    [[nodiscard]] HandleType BeginLoad(const std::string& Key, const std::string& CookedPath) {
        const u32 Index = AllocateSlot();
        Slot& Fresh = Slots[Index];
        Fresh.Key = Key;
        Fresh.RefCount = 1;
        Fresh.State = AssetLoadState::Loading;
        Fresh.Alive = true;
        Fresh.LoadJob = {};
        Fresh.Data.reset();

        const HandleType Handle{.Index = Index, .Generation = Fresh.Generation};
        ByKey[Key] = Handle;
        if (!CookedPath.empty()) {
            ByKey[CookedPath] = Handle;
        }
        return Handle;
    }

    // Finishes a BeginLoad. A null `Data` marks the slot Failed; otherwise it becomes Ready and is
    // additionally reachable through its content hash. A handle that went stale meanwhile is ignored.
    void CompleteLoad(HandleType Handle, DataPtr Data, const core::Uuid& ContentHash) {
        Slot* Live = FindLive(Handle);
        if (Live == nullptr) {
            return;
        }
        if (Data == nullptr) {
            Live->State = AssetLoadState::Failed;
            return;
        }
        Live->Data = std::move(Data);
        Live->State = AssetLoadState::Ready;
        if (ContentHash.IsValid()) {
            ByKey.try_emplace(ContentHash.ToString(), Handle);
        }
    }

    // Publishes in-memory data under `Key` as Ready with one new reference. Re-registering an
    // existing key replaces the data and bumps the generation, so earlier handles go stale while
    // every key of that slot follows the new handle.
    [[nodiscard]] HandleType RegisterMemory(const std::string& Key, DataPtr Data) {
        if (const auto Existing = ByKey.find(Key); Existing != ByKey.end()) {
            const u32 Index = Existing->second.Index;
            Slot& Reused = Slots[Index];
            // Old handles go stale with the generation, so the references they held go with them: the
            // releases of their leases are ignored, and a count carried over would never reach zero.
            BumpGeneration(Reused);
            Reused.RefCount = 1;
            Reused.LoadJob = {};
            Reused.Data = std::move(Data);
            Reused.State = AssetLoadState::Ready;
            const HandleType Updated{.Index = Index, .Generation = Reused.Generation};
            for (auto& [AliasKey, AliasHandle] : ByKey) {
                if (AliasHandle.Index == Index) {
                    AliasHandle = Updated;
                }
            }
            return Updated;
        }

        const u32 Index = AllocateSlot();
        Slot& Fresh = Slots[Index];
        Fresh.Key = Key;
        Fresh.RefCount = 1;
        Fresh.State = AssetLoadState::Ready;
        Fresh.Alive = true;
        Fresh.LoadJob = {};
        Fresh.Data = std::move(Data);

        const HandleType Handle{.Index = Index, .Generation = Fresh.Generation};
        ByKey[Key] = Handle;
        return Handle;
    }

    void Retain(HandleType Handle) {
        if (Slot* Live = FindLive(Handle); Live != nullptr) {
            ++Live->RefCount;
        }
    }

    void Release(HandleType Handle) {
        if (Slot* Live = FindLive(Handle); Live != nullptr && Live->RefCount > 0) {
            --Live->RefCount;
        }
    }

    void SetLoadJob(HandleType Handle, core::JobHandle Job) {
        if (Slot* Live = FindLive(Handle); Live != nullptr) {
            Live->LoadJob = std::move(Job);
        }
    }

    [[nodiscard]] core::JobHandle GetLoadJob(HandleType Handle) const {
        const Slot* Live = FindLive(Handle);
        return (Live != nullptr) ? Live->LoadJob : core::JobHandle{};
    }

    [[nodiscard]] AssetLoadState GetState(HandleType Handle) const {
        const Slot* Live = FindLive(Handle);
        return (Live != nullptr) ? Live->State : AssetLoadState::Unloaded;
    }

    // Null unless the handle is live and Ready.
    [[nodiscard]] DataPtr Get(HandleType Handle) const {
        const Slot* Live = FindLive(Handle);
        return (Live != nullptr && Live->State == AssetLoadState::Ready) ? Live->Data : nullptr;
    }

    // Ready data reachable through `Key`, without taking a reference. Null on a miss.
    [[nodiscard]] DataPtr FindReady(const std::string& Key) const {
        const auto Found = ByKey.find(Key);
        return (Found != ByKey.end()) ? Get(Found->second) : nullptr;
    }

    [[nodiscard]] u32 GetRefCount(HandleType Handle) const {
        const Slot* Live = FindLive(Handle);
        return (Live != nullptr) ? Live->RefCount : 0u;
    }

    // Frees every Failed slot regardless of references, so a later request retries the load.
    void PurgeFailed() {
        for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
            if (Slots[Index].Alive && Slots[Index].State == AssetLoadState::Failed) {
                Slots[Index].RefCount = 0;
                FreeSlot(Index);
            }
        }
    }

    // Frees every slot with no references that is not mid-load. Returns how many were freed.
    u32 CollectUnreferenced() {
        u32 Evicted = 0;
        for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
            const Slot& Candidate = Slots[Index];
            if (Candidate.Alive && Candidate.RefCount == 0 && Candidate.State != AssetLoadState::Loading) {
                FreeSlot(Index);
                ++Evicted;
            }
        }
        return Evicted;
    }

    [[nodiscard]] u32 CountAlive() const {
        u32 Alive = 0;
        for (const Slot& Candidate : Slots) {
            if (Candidate.Alive) {
                ++Alive;
            }
        }
        return Alive;
    }

    void Clear() {
        Slots.clear();
        FreeIndices.clear();
        ByKey.clear();
    }

private:
    struct Slot {
        std::string Key;
        u32 Generation = 1;
        u32 RefCount = 0;
        AssetLoadState State = AssetLoadState::Unloaded;
        bool Alive = false;
        core::JobHandle LoadJob{};
        DataPtr Data;
    };

    [[nodiscard]] const Slot* FindLive(HandleType Handle) const {
        if (!Handle.IsValid() || Handle.Index >= Slots.size()) {
            return nullptr;
        }
        const Slot& Candidate = Slots[Handle.Index];
        return (Candidate.Alive && Candidate.Generation == Handle.Generation) ? &Candidate : nullptr;
    }

    [[nodiscard]] Slot* FindLive(HandleType Handle) {
        if (!Handle.IsValid() || Handle.Index >= Slots.size()) {
            return nullptr;
        }
        Slot& Candidate = Slots[Handle.Index];
        return (Candidate.Alive && Candidate.Generation == Handle.Generation) ? &Candidate : nullptr;
    }

    [[nodiscard]] u32 AllocateSlot() {
        if (!FreeIndices.empty()) {
            const u32 Index = FreeIndices.back();
            FreeIndices.pop_back();
            return Index;
        }
        Slots.emplace_back();
        return static_cast<u32>(Slots.size() - 1u);
    }

    // Generation 0 is the invalid handle, so wrap-around skips it.
    static void BumpGeneration(Slot& Target) {
        ++Target.Generation;
        if (Target.Generation == 0) {
            Target.Generation = 1;
        }
    }

    void FreeSlot(u32 Index) {
        std::erase_if(ByKey, [Index](const auto& Pair) {
            return Pair.second.Index == Index;
        });
        Slot& Target = Slots[Index];
        Target.Data.reset();
        Target.Key.clear();
        Target.State = AssetLoadState::Unloaded;
        Target.Alive = false;
        Target.LoadJob = {};
        BumpGeneration(Target);
        FreeIndices.push_back(Index);
    }

    std::vector<Slot> Slots;
    std::vector<u32> FreeIndices;
    std::unordered_map<std::string, HandleType> ByKey;
};

}  // namespace plana::asset
