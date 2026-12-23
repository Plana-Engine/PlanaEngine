#include "ShadowCache.h"

#include <algorithm>
#include <bit>

namespace plana::render {

ShadowContentKey& ShadowContentKey::Add(u64 Part) noexcept {
    // The finalizer of SplitMix64.
    u64 Mixed = Value ^ (Part + 0x9E3779B97F4A7C15ULL + (Value << 6u) + (Value >> 2u));
    Mixed = (Mixed ^ (Mixed >> 30u)) * 0xBF58476D1CE4E5B9ULL;
    Mixed = (Mixed ^ (Mixed >> 27u)) * 0x94D049BB133111EBULL;
    Value = Mixed ^ (Mixed >> 31u);
    return *this;
}

ShadowContentKey& ShadowContentKey::Add(f64 Part) noexcept {
    return Add(std::bit_cast<u64>(Part));
}

ShadowContentKey& ShadowContentKey::Add(const core::Vec3& Part) noexcept {
    return Add(core::Vec2{Part.x, Part.y}).Add(f64{Part.z});
}

ShadowContentKey& ShadowContentKey::Add(const core::Vec2& Part) noexcept {
    return Add((u64{std::bit_cast<u32>(Part.x)} << 32u) | std::bit_cast<u32>(Part.y));
}

ShadowContentKey& ShadowContentKey::Add(const core::Mat4& Part) noexcept {
    for (i32 Column = 0; Column < 4; ++Column) {
        Add(core::Vec2{Part[Column].x, Part[Column].y}).Add(core::Vec2{Part[Column].z, Part[Column].w});
    }
    return *this;
}

void StillCasterHistory::BeginFrame(usize MaxCasters) {
    PreviousFrame.swap(ThisFrame);
    ThisFrame.assign(std::bit_ceil((MaxCasters + 1u) * 2u), SeenCaster{});
}

bool StillCasterHistory::ObserveIsStill(u64 CasterKey) noexcept {
    const SeenCaster& Previous = PreviousFrame[FindSlot(PreviousFrame, CasterKey)];
    const u32 Frames = Previous.Key == CasterKey ? std::min(Previous.Frames + 1u, StillAfterFrames) : 0u;
    ThisFrame[FindSlot(ThisFrame, CasterKey)] = SeenCaster{.Key = CasterKey, .Frames = Frames};
    return Frames == StillAfterFrames;
}

usize StillCasterHistory::FindSlot(const std::vector<SeenCaster>& Table, u64 CasterKey) noexcept {
    const usize Mask = Table.size() - 1u;
    usize Slot = static_cast<usize>(CasterKey) & Mask;
    while (Table[Slot].Key != 0u && Table[Slot].Key != CasterKey) {
        Slot = (Slot + 1u) & Mask;
    }
    return Slot;
}

}  // namespace plana::render
