#pragma once

#include <array>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::water {

struct SeaComponent;

struct SeaPoint {
    core::Vec3 OffsetM{0.0f, 0.0f, 0.0f};  // of the water that rests at this place
    f32 Fold = 1.0f;  // below 0 the crest has folded over itself
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    core::Vec2 Slope{0.0f, 0.0f};  // how much the surface climbs along x and z
    f32 Foam = 0.0f;  // how much of the water is white, 0 to 1
};

// Repeats every SizeM along x and z.
struct SeaWavePatch {
    static constexpr u32 Cells = 128;

    f32 SizeM = 0.0f;
    std::vector<SeaPoint> Points;  // Cells rows along z of Cells points along x

    [[nodiscard]] SeaPoint Sample(const core::DVec2& PositionXzM) const;

    // Folded crests turn white. What an earlier moment of this patch left fades over the time between them.
    void AddFoam(const SeaWavePatch* Earlier, f32 PassedSec);
};

// Long, middle and short waves, each on a patch of its own.
struct SeaSurface {
    static constexpr usize PatchCount = 3;

    f64 TimeSec = 0.0;
    std::array<SeaWavePatch, PatchCount> Patches;

    // The surface straight above or below a place, measured from the still water. OffsetM.y is its height.
    // PatchesLeft: how much of the waves of each patch is there, 0 to 1.
    [[nodiscard]] SeaPoint FindAt(
        const core::DVec2& PositionXzM,
        const core::Vec3& PatchesLeft = core::Vec3{1.0f}
    ) const;
};

// The waves wind raises, as sums of sine waves whose sizes follow measured seas (JONSWAP in water of finite depth).
// They travel along -Z. The same conditions and time always give the same surface.
class SeaWaves {
public:
    explicit SeaWaves(const SeaComponent& Sea);

    [[nodiscard]] SeaWavePatch Simulate(usize PatchIndex, f64 TimeSec) const;

private:
    struct Wave {
        core::Vec2 WaveVector{0.0f, 0.0f};  // rad/m
        f32 AngularSpeed = 0.0f;
        // Height, as a complex number, of the wave along the vector and of the one against it.
        core::Vec2 Along{0.0f, 0.0f};
        core::Vec2 Against{0.0f, 0.0f};
    };

    std::array<std::vector<Wave>, SeaSurface::PatchCount> Waves;
};

}  // namespace plana::water
