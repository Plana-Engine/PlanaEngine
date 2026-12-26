#pragma once

#include <atomic>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::world {

// The skinning matrices of one pose. Two palettes with the same revision hold the same matrices, so what was made from
// one of them can be kept for the other.
class SkinningPalette {
public:
    [[nodiscard]] std::vector<core::Mat4>& Edit() {
        static std::atomic<u64> LastRevision{0};
        Revision = LastRevision.fetch_add(1u, std::memory_order_relaxed) + 1u;
        return Matrices;
    }

    [[nodiscard]] const std::vector<core::Mat4>& Get() const noexcept {
        return Matrices;
    }

    [[nodiscard]] u64 GetRevision() const noexcept {
        return Revision;
    }

private:
    std::vector<core::Mat4> Matrices;
    u64 Revision = 0;
};

}  // namespace plana::world
