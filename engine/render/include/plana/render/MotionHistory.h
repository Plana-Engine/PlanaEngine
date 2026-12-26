#pragma once

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

struct MotionMorphWeight {
    std::string MeshLogicalPath;
    std::string MorphTargetName;
    i32 MorphTargetIndex = -1;
    f32 Weight = 0.0f;
};

// What moved in the last drawn frame. The lists keep their memory from frame to frame.
class MotionHistoryCache {
public:
    void BeginExtraction(bool RecordHistory = true);

    [[nodiscard]] usize PreviousObjectCount() const noexcept {
        return PreviousTransforms.size();
    }

    void TrackObject(RenderObject& Object, u32 SubNodeIndex);

    // The list of a recent extraction with these slices, or null.
    [[nodiscard]] std::shared_ptr<const BonePaletteList> FindBonePalettes(
        std::span<const BonePaletteSlice> Slices
    ) const;
    // A list to fill; it holds old palettes until then.
    [[nodiscard]] std::shared_ptr<BonePaletteList> TakeBonePalettes();
    void RecordPoses(const RenderPoses& Poses);
    // Without lists before the first committed extraction.
    [[nodiscard]] const RenderPoses& GetPreviousPoses() const noexcept {
        return PreviousPoses;
    }

    [[nodiscard]] const std::vector<MotionMorphWeight>* FindPreviousMorphWeights(u64 PoseKey) const;
    void RecordMorphWeights(u64 PoseKey, std::vector<MotionMorphWeight> Weights);

    void Commit();
    void Clear();

private:
    struct ObjectKey {
        u64 EntityId = 0;
        u32 SubNodeIndex = 0;

        constexpr auto operator<=>(const ObjectKey&) const noexcept = default;
    };
    struct TrackedTransform {
        ObjectKey Key;
        core::WorldPosition64 Position{0.0, 0.0, 0.0};
        core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    };
    struct TrackedMorphs {
        u64 PoseKey = 0;
        std::vector<MotionMorphWeight> Weights;
    };

    void ClearNext();

    bool Recording = true;
    // The previous lists are sorted by key.
    std::vector<TrackedTransform> PreviousTransforms;
    std::vector<TrackedTransform> NextTransforms;
    std::vector<TrackedMorphs> PreviousMorphs;
    std::vector<TrackedMorphs> NextMorphs;
    RenderPoses PreviousPoses;
    RenderPoses NextPoses;
    // Scenes share these lists. One that no scene holds any more is filled again.
    std::vector<std::shared_ptr<BonePaletteList>> BonePaletteLists;
};

}  // namespace plana::render
