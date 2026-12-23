#include "plana/render/LocalLightOrder.h"

#include <algorithm>
#include <numeric>
#include <utility>

namespace plana::render {

LocalLightKind LocalLightKindOf(const RenderLocalLight& Light) noexcept {
    if (Light.Type == RenderLocalLightType::Rect) {
        return LocalLightKind::Rect;
    }
    return Light.SourceAreaM2 > 0.0f ? LocalLightKind::PointOrSpotWithSource : LocalLightKind::PointOrSpot;
}

void SortLocalLightsByKind(RenderScene& Scene) {
    std::vector<RenderLocalLight>& Lights = Scene.LocalLights;
    if (std::ranges::is_sorted(Lights, {}, LocalLightKindOf)) {
        return;
    }
    std::vector<u32> OldIndices(Lights.size());
    std::iota(OldIndices.begin(), OldIndices.end(), 0u);
    std::ranges::stable_sort(OldIndices, {}, [&](u32 Index) {
        return LocalLightKindOf(Lights[Index]);
    });

    std::vector<RenderLocalLight> Sorted;
    Sorted.reserve(Lights.size());
    std::vector<u32> NewIndices(Lights.size());
    for (const u32 OldIndex : OldIndices) {
        NewIndices[OldIndex] = static_cast<u32>(Sorted.size());
        Sorted.push_back(std::move(Lights[OldIndex]));
    }
    Lights = std::move(Sorted);
    for (RenderObject& Object : Scene.Objects) {
        if (Object.SourceOfLight) {
            Object.SourceOfLight = NewIndices[*Object.SourceOfLight];
        }
    }
}

u32 FindFirstLocalLight(const std::vector<RenderLocalLight>& SortedLights, LocalLightKind Kind) noexcept {
    return static_cast<u32>(std::ranges::lower_bound(SortedLights, Kind, {}, LocalLightKindOf) - SortedLights.begin());
}

}  // namespace plana::render
