#include "plana/render/MotionHistory.h"

#include <utility>

namespace plana::render {

void MotionHistoryCache::BeginExtraction() {
    NextTransforms.clear();
    NextTransforms.reserve(PrevTransforms.size() + 16u);
    NextBonePalettes.clear();
    NextMorphWeights.clear();
}

void MotionHistoryCache::TrackObject(RenderObject& Obj, u32 SubNodeIndex) {
    const u64 Key = (Obj.EntityId * 1315423911ULL) ^ static_cast<u64>(SubNodeIndex + 1u);
    if (const auto Found = PrevTransforms.find(Key); Found != PrevTransforms.end()) {
        Obj.PrevWorldPosition = Found->second.Position;
        Obj.PrevRotation = Found->second.Rotation;
        Obj.PrevScale = Found->second.Scale;
        Obj.HasPrevTransform = true;
    }
    NextTransforms[Key] = CachedTransform{
        .Position = Obj.WorldPosition,
        .Rotation = Obj.Rotation,
        .Scale = Obj.Scale,
    };
}

void MotionHistoryCache::TrackBonePalette(
    u64 OwnerKey,
    std::span<const core::Mat4> Palette,
    std::vector<core::Mat4>& OutPrevPalettes
) {
    const auto PrevIt = PrevBonePalettes.find(OwnerKey);
    if (PrevIt != PrevBonePalettes.end() && PrevIt->second.size() == Palette.size()) {
        OutPrevPalettes.insert(OutPrevPalettes.end(), PrevIt->second.begin(), PrevIt->second.end());
    } else {
        OutPrevPalettes.insert(OutPrevPalettes.end(), Palette.begin(), Palette.end());
    }
    NextBonePalettes.emplace(OwnerKey, std::vector<core::Mat4>(Palette.begin(), Palette.end()));
}

const std::vector<MotionMorphWeight>* MotionHistoryCache::FindPrevMorphWeights(u64 Key) const {
    const auto Found = PrevMorphWeights.find(Key);
    return (Found != PrevMorphWeights.end()) ? &Found->second : nullptr;
}

bool MotionHistoryCache::HasRecordedMorphWeights(u64 Key) const {
    return NextMorphWeights.contains(Key);
}

void MotionHistoryCache::RecordMorphWeights(u64 Key, std::vector<MotionMorphWeight> Weights) {
    NextMorphWeights.emplace(Key, std::move(Weights));
}

void MotionHistoryCache::Commit() {
    PrevTransforms = std::move(NextTransforms);
    PrevBonePalettes = std::move(NextBonePalettes);
    PrevMorphWeights = std::move(NextMorphWeights);
    NextTransforms.clear();
    NextBonePalettes.clear();
    NextMorphWeights.clear();
}

void MotionHistoryCache::Clear() {
    PrevTransforms.clear();
    PrevBonePalettes.clear();
    PrevMorphWeights.clear();
    NextTransforms.clear();
    NextBonePalettes.clear();
    NextMorphWeights.clear();
}

}  // namespace plana::render
