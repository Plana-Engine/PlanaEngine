#pragma once

#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

// A hash of everything a kept shadow map was drawn from. What is not in it cannot make the map be drawn again.
class ShadowContentKey {
public:
    ShadowContentKey& Add(u64 Part) noexcept;
    ShadowContentKey& Add(f64 Part) noexcept;
    ShadowContentKey& Add(const core::Vec2& Part) noexcept;
    ShadowContentKey& Add(const core::Vec3& Part) noexcept;
    ShadowContentKey& Add(const core::Mat4& Part) noexcept;

    [[nodiscard]] u64 GetValue() const noexcept {
        return Value;
    }

private:
    u64 Value = 0x9E3779B97F4A7C15ULL;
};

// Tells the shadow casters that stay as they are from those that change. It knows a caster only by its content key, so
// one that moves, changes its mesh detail or its cut-out is a new caster.
class StillCasterHistory {
public:
    static constexpr u32 StillAfterFrames = 16;

    void BeginFrame(usize MaxCasters);
    [[nodiscard]] bool ObserveIsStill(u64 CasterKey) noexcept;

private:
    struct SeenCaster {
        u64 Key = 0;
        u32 Frames = 0;
    };

    // The keys are hashes already, so each frame is an open table that is never more than half full.
    [[nodiscard]] static usize FindSlot(const std::vector<SeenCaster>& Table, u64 CasterKey) noexcept;

    std::vector<SeenCaster> PreviousFrame = std::vector<SeenCaster>(2);
    std::vector<SeenCaster> ThisFrame = std::vector<SeenCaster>(2);
};

// What a tile of the local shadow atlas and of its still layer hold after a frame.
struct KeptShadowTile {
    u32 X = 0;
    u32 Y = 0;
    u32 Size = 0;
    u64 StillKey = 0;
    bool AtlasHasMovingCasters = false;
};

}  // namespace plana::render
