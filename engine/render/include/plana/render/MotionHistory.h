#pragma once

#include <span>
#include <string>
#include <unordered_map>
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

class MotionHistoryCache {
public:
    void BeginExtraction(bool RecordHistory = true);

    [[nodiscard]] usize PreviousObjectCount() const noexcept {
        return PreviousTransforms.size();
    }

    void TrackObject(RenderObject& Object, u32 SubNodeIndex);

    void TrackBonePalette(
        u64 OwnerKey,
        std::span<const core::Mat4> Palette,
        std::vector<core::Mat4>& OutPreviousPalettes
    );

    [[nodiscard]] const std::vector<MotionMorphWeight>* FindPreviousMorphWeights(u64 Key) const;
    [[nodiscard]] bool NeedsMorphWeights(u64 Key) const;
    void RecordMorphWeights(u64 Key, std::vector<MotionMorphWeight> Weights);

    void Commit();
    void Clear();

private:
    struct CachedTransform {
        core::WorldPosition64 Position{0.0, 0.0, 0.0};
        core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    };

    bool Recording = true;
    std::unordered_map<u64, CachedTransform> PreviousTransforms;
    std::unordered_map<u64, std::vector<core::Mat4>> PreviousBonePalettes;
    std::unordered_map<u64, std::vector<MotionMorphWeight>> PreviousMorphWeights;
    std::unordered_map<u64, CachedTransform> NextTransforms;
    std::unordered_map<u64, std::vector<core::Mat4>> NextBonePalettes;
    std::unordered_map<u64, std::vector<MotionMorphWeight>> NextMorphWeights;
};

}  // namespace plana::render
