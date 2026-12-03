#pragma once

#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

// One morph target weight of a skinned mesh as seen by the previous presented frame.
struct MotionMorphWeight {
    std::string MeshLogicalPath;
    std::string MorphTargetName;
    i32 MorphTargetIndex = -1;
    f32 Weight = 0.0f;
};

// Previous-frame object transforms, bone palettes and morph weights for TAA and motion vectors.
// Each render scene extraction reads the committed history and records the current frame into a pending
// set; only Commit() (the frame that is actually presented) promotes it, so offscreen captures and other
// extra extractions never disturb the next frame's motion vectors.
class MotionHistoryCache {
public:
    // Starts recording a new extraction (drops anything recorded but not committed).
    void BeginExtraction();

    // Fills Obj.Prev* from the committed history and records Obj's current transform.
    void TrackObject(RenderObject& Obj, u32 SubNodeIndex);

    // Appends the committed palette for OwnerKey to OutPrevPalettes (the current one when there is no history
    // or the joint count changed) and records the current palette.
    void TrackBonePalette(u64 OwnerKey, std::span<const core::Mat4> Palette, std::vector<core::Mat4>& OutPrevPalettes);

    // Committed morph weights for Key, or nullptr when the key has no history.
    [[nodiscard]] const std::vector<MotionMorphWeight>* FindPrevMorphWeights(u64 Key) const;
    [[nodiscard]] bool HasRecordedMorphWeights(u64 Key) const;
    void RecordMorphWeights(u64 Key, std::vector<MotionMorphWeight> Weights);

    // Promotes the extraction recorded since BeginExtraction() to the committed history.
    void Commit();
    void Clear();

private:
    struct CachedTransform {
        core::WorldPos64 Position{0.0, 0.0, 0.0};
        core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    };

    std::unordered_map<u64, CachedTransform> PrevTransforms;
    std::unordered_map<u64, std::vector<core::Mat4>> PrevBonePalettes;
    std::unordered_map<u64, std::vector<MotionMorphWeight>> PrevMorphWeights;
    std::unordered_map<u64, CachedTransform> NextTransforms;
    std::unordered_map<u64, std::vector<core::Mat4>> NextBonePalettes;
    std::unordered_map<u64, std::vector<MotionMorphWeight>> NextMorphWeights;
};

}  // namespace plana::render
