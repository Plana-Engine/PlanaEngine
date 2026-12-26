#include "plana/render/MotionHistory.h"

#include <algorithm>
#include <functional>
#include <utility>

namespace plana::render {

namespace {

template <typename EntryType, typename KeyType, typename Projection>
[[nodiscard]] const EntryType* FindSorted(
    const std::vector<EntryType>& Entries,
    const KeyType& Key,
    Projection KeyOf
) noexcept {
    const auto Found = std::ranges::lower_bound(Entries, Key, {}, KeyOf);
    return Found != Entries.end() && std::invoke(KeyOf, *Found) == Key ? &*Found : nullptr;
}

}  // namespace

const BonePaletteSlice* BonePaletteList::Find(u64 PoseKey) const noexcept {
    return FindSorted(Slices, PoseKey, &BonePaletteSlice::PoseKey);
}

void MotionHistoryCache::ClearNext() {
    NextTransforms.clear();
    NextMorphs.clear();
    NextPoses = {};
}

void MotionHistoryCache::BeginExtraction(bool RecordHistory) {
    Recording = RecordHistory;
    ClearNext();
}

void MotionHistoryCache::TrackObject(RenderObject& Object, u32 SubNodeIndex) {
    const ObjectKey Key{.EntityId = Object.EntityId, .SubNodeIndex = SubNodeIndex};
    if (const TrackedTransform* const Previous = FindSorted(PreviousTransforms, Key, &TrackedTransform::Key)) {
        Object.PreviousWorldPosition = Previous->Position;
        Object.PreviousRotation = Previous->Rotation;
        Object.PreviousScale = Previous->Scale;
        Object.HasPreviousTransform = true;
    }
    if (Recording) {
        NextTransforms.push_back(
            TrackedTransform{
                .Key = Key,
                .Position = Object.WorldPosition,
                .Rotation = Object.Rotation,
                .Scale = Object.Scale,
            }
        );
    }
}

std::shared_ptr<const BonePaletteList> MotionHistoryCache::FindBonePalettes(
    std::span<const BonePaletteSlice> Slices
) const {
    const auto Found = std::ranges::find_if(BonePaletteLists, [Slices](const std::shared_ptr<BonePaletteList>& List) {
        return std::ranges::equal(List->Slices, Slices);
    });
    return Found != BonePaletteLists.end() ? *Found : nullptr;
}

std::shared_ptr<BonePaletteList> MotionHistoryCache::TakeBonePalettes() {
    const auto IsFree = [](const std::shared_ptr<BonePaletteList>& List) {
        return List.use_count() == 1;
    };
    const auto Free = std::ranges::find_if(BonePaletteLists, IsFree);
    return Free != BonePaletteLists.end() ? *Free : BonePaletteLists.emplace_back(std::make_shared<BonePaletteList>());
}

void MotionHistoryCache::RecordPoses(const RenderPoses& Poses) {
    if (Recording) {
        NextPoses = Poses;
    }
}

const std::vector<MotionMorphWeight>* MotionHistoryCache::FindPreviousMorphWeights(u64 PoseKey) const {
    const TrackedMorphs* const Found = FindSorted(PreviousMorphs, PoseKey, &TrackedMorphs::PoseKey);
    return Found != nullptr ? &Found->Weights : nullptr;
}

void MotionHistoryCache::RecordMorphWeights(u64 PoseKey, std::vector<MotionMorphWeight> Weights) {
    if (Recording) {
        NextMorphs.push_back(TrackedMorphs{.PoseKey = PoseKey, .Weights = std::move(Weights)});
    }
}

void MotionHistoryCache::Commit() {
    if (!Recording) {
        return;
    }
    std::ranges::sort(NextTransforms, {}, &TrackedTransform::Key);
    std::ranges::sort(NextMorphs, {}, &TrackedMorphs::PoseKey);
    std::swap(PreviousTransforms, NextTransforms);
    std::swap(PreviousMorphs, NextMorphs);
    std::swap(PreviousPoses, NextPoses);
    ClearNext();
}

void MotionHistoryCache::Clear() {
    PreviousTransforms.clear();
    PreviousMorphs.clear();
    PreviousPoses = {};
    ClearNext();
}

}  // namespace plana::render
