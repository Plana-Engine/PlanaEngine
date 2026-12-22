#pragma once

#include <memory>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "plana/asset/AssetTypes.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::asset {

struct MovedAssetRoute {
    std::string Key;
    std::string OldCookedPath;
};

template <typename DataType, typename HandleType>
class AssetTable {
public:
    using DataPtr = std::shared_ptr<const DataType>;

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

    void CompleteLoad(HandleType Handle, DataPtr Data, const core::Uuid& ContentHash) {
        Slot* Live = FindLive(Handle);
        if (Live == nullptr) {
            return;
        }
        Live->LoadJob = {};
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

    [[nodiscard]] HandleType RegisterMemory(const std::string& Key, DataPtr Data) {
        if (const auto Existing = ByKey.find(Key); Existing != ByKey.end()) {
            const u32 Index = Existing->second.Index;
            Slot& Reused = Slots[Index];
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

    [[nodiscard]] DataPtr Get(HandleType Handle) const {
        const Slot* Live = FindLive(Handle);
        return (Live != nullptr && Live->State == AssetLoadState::Ready) ? Live->Data : nullptr;
    }

    [[nodiscard]] DataPtr FindReady(const std::string& Key) const {
        const auto Found = ByKey.find(Key);
        return (Found != ByKey.end()) ? Get(Found->second) : nullptr;
    }

    [[nodiscard]] u32 GetRefCount(HandleType Handle) const {
        const Slot* Live = FindLive(Handle);
        return (Live != nullptr) ? Live->RefCount : 0u;
    }

    void PurgeFailed() {
        for (u32 Index = 0; Index < static_cast<u32>(Slots.size()); ++Index) {
            if (Slots[Index].Alive && Slots[Index].State == AssetLoadState::Failed) {
                Slots[Index].RefCount = 0;
                FreeSlot(Index);
            }
        }
    }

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

    // Frees every slot loaded from a route that moved, so its leases read Unloaded and its holders ask again.
    // Returns the moved keys that were in use.
    [[nodiscard]] std::vector<std::string> FreeMoved(const std::vector<MovedAssetRoute>& Moved) {
        std::vector<std::string> InUse;
        std::set<u32> Freed;
        for (const MovedAssetRoute& Route : Moved) {
            const auto Loaded = ByKey.find(Route.Key);
            const auto FromOldPath = ByKey.find(Route.OldCookedPath);
            if (Loaded == ByKey.end() || FromOldPath == ByKey.end() || Loaded->second != FromOldPath->second) {
                continue;
            }
            const u32 Index = Loaded->second.Index;
            Freed.insert(Index);
            if (Slots[Index].RefCount > 0) {
                InUse.push_back(Route.Key);
            }
        }
        for (const u32 Index : Freed) {
            FreeSlot(Index);
        }
        return InUse;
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
