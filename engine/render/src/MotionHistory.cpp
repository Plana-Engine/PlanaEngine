#include "plana/render/MotionHistory.h"

#include <utility>

namespace plana::render {

void MotionHistoryCache::BeginExtraction() {
    NextTransforms.clear();
    NextTransforms.reserve(PreviousTransforms.size() + 16u);
    NextBonePalettes.clear();
    NextMorphWeights.clear();
}

void MotionHistoryCache::TrackObject(RenderObject& Object, u32 SubNodeIndex) {
    const u64 Key = (Object.EntityId * 1315423911ULL) ^ static_cast<u64>(SubNodeIndex + 1u);
    if (const auto Found = PreviousTransforms.find(Key); Found != PreviousTransforms.end()) {
        Object.PreviousWorldPosition = Found->second.Position;
        Object.PreviousRotation = Found->second.Rotation;
        Object.PreviousScale = Found->second.Scale;
        Object.HasPreviousTransform = true;
    }
    NextTransforms[Key] = CachedTransform{
        .Position = Object.WorldPosition,
        .Rotation = Object.Rotation,
        .Scale = Object.Scale,
    };
}

void MotionHistoryCache::TrackBonePalette(
    u64 OwnerKey,
    std::span<const core::Mat4> Palette,
    std::vector<core::Mat4>& OutPreviousPalettes
) {
    const auto PreviousIt = PreviousBonePalettes.find(OwnerKey);
    if (PreviousIt != PreviousBonePalettes.end() && PreviousIt->second.size() == Palette.size()) {
        OutPreviousPalettes.insert(OutPreviousPalettes.end(), PreviousIt->second.begin(), PreviousIt->second.end());
    } else {
        OutPreviousPalettes.insert(OutPreviousPalettes.end(), Palette.begin(), Palette.end());
    }
    NextBonePalettes.emplace(OwnerKey, std::vector<core::Mat4>(Palette.begin(), Palette.end()));
}

const std::vector<MotionMorphWeight>* MotionHistoryCache::FindPreviousMorphWeights(u64 Key) const {
    const auto Found = PreviousMorphWeights.find(Key);
    return (Found != PreviousMorphWeights.end()) ? &Found->second : nullptr;
}

bool MotionHistoryCache::HasRecordedMorphWeights(u64 Key) const {
    return NextMorphWeights.contains(Key);
}

void MotionHistoryCache::RecordMorphWeights(u64 Key, std::vector<MotionMorphWeight> Weights) {
    NextMorphWeights.emplace(Key, std::move(Weights));
}

void MotionHistoryCache::Commit() {
    PreviousTransforms = std::move(NextTransforms);
    PreviousBonePalettes = std::move(NextBonePalettes);
    PreviousMorphWeights = std::move(NextMorphWeights);
    NextTransforms.clear();
    NextBonePalettes.clear();
    NextMorphWeights.clear();
}

void MotionHistoryCache::Clear() {
    PreviousTransforms.clear();
    PreviousBonePalettes.clear();
    PreviousMorphWeights.clear();
    NextTransforms.clear();
    NextBonePalettes.clear();
    NextMorphWeights.clear();
}

}  // namespace plana::render
