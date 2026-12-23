#pragma once

#include <optional>
#include <utility>
#include <vector>

#include "plana/core/Types.h"

namespace plana::rhi {

// Owns objects that the outside names by handle. Taking an object out gives its slot a new generation, so old handles
// to it find nothing, also after the slot holds another object.
template <typename HandleType, typename ObjectType>
class HandleTable {
public:
    [[nodiscard]] HandleType Add(ObjectType Object) {
        u32 Index = static_cast<u32>(Slots.size());
        if (FreeIndices.empty()) {
            Slots.emplace_back();
        } else {
            Index = FreeIndices.back();
            FreeIndices.pop_back();
        }
        Slot& Free = Slots[Index];
        Free.Object = std::move(Object);
        return HandleType{.Index = Index, .Generation = Free.Generation};
    }

    [[nodiscard]] auto* Find(this auto& Self, HandleType Handle) noexcept {
        auto* const Held = Handle.Index < Self.Slots.size() ? &Self.Slots[Handle.Index] : nullptr;
        return Held != nullptr && Held->Generation == Handle.Generation && Held->Object.has_value() ? &*Held->Object
                                                                                                    : nullptr;
    }

    [[nodiscard]] std::optional<ObjectType> Take(HandleType Handle) {
        if (Find(Handle) == nullptr) {
            return std::nullopt;
        }
        Slot& Taken = Slots[Handle.Index];
        Taken.Generation = Taken.Generation == 0xFFFFFFFFu ? 1u : Taken.Generation + 1u;
        FreeIndices.push_back(Handle.Index);
        return std::exchange(Taken.Object, std::nullopt);
    }

    [[nodiscard]] std::vector<ObjectType> TakeAll() {
        std::vector<ObjectType> Objects;
        for (Slot& Each : Slots) {
            if (Each.Object.has_value()) {
                Objects.push_back(std::move(*Each.Object));
            }
        }
        Slots.clear();
        FreeIndices.clear();
        return Objects;
    }

private:
    struct Slot {
        std::optional<ObjectType> Object;
        u32 Generation = 1;
    };

    std::vector<Slot> Slots;
    std::vector<u32> FreeIndices;
};

}  // namespace plana::rhi
