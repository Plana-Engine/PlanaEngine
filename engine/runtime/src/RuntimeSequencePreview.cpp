// A sequence preview shows a cutscene while editing. The simulation stays paused, so the game does not start, and the
// sequence jumps to any time with the same request a game sends. While it plays, FixedTime::PreviewsSequence lets only
// the sequence's clock, sound and animation move on. What it moved leaves with the world that StopPlay loads again.

#include <algorithm>
#include <cmath>
#include <format>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "RuntimeImpl.h"
#include "SequenceSystems.h"
#include "plana/core/Log.h"
#include "plana/runtime/Runtime.h"
#include "plana/runtime/SequenceFormat.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SequencePlayer.h"
#include "plana/world/World.h"

namespace plana::runtime {

namespace {

[[nodiscard]] std::string FileLabel(const std::string& Path) {
    return Path.substr(Path.find_last_of('/') + 1);
}

void AddShots(const std::vector<f32>& Cuts, f64 EndSec, std::vector<SequenceTrackSpan>& Out) {
    f64 StartSec = 0.0;
    const auto AddShot = [&](f64 ShotEndSec) {
        if (ShotEndSec > StartSec) {
            Out.push_back({.StartSec = StartSec, .EndSec = ShotEndSec, .Label = std::format("{}", Out.size() + 1)});
            StartSec = ShotEndSec;
        }
    };
    for (const f32 Cut : Cuts) {
        AddShot(std::min(static_cast<f64>(Cut), EndSec));
    }
    AddShot(EndSec);
}

[[nodiscard]] std::vector<f32> ListKeyCuts(const std::vector<SequenceKey>& Keys) {
    std::vector<f32> Cuts;
    for (usize Index = 1; Index < Keys.size(); ++Index) {
        if (Keys[Index].TimeSec == Keys[Index - 1].TimeSec) {
            Cuts.push_back(Keys[Index].TimeSec);
        }
    }
    return Cuts;
}

// The game binds what it spawns while it plays; a preview spawns a stand-in where the player stands.
void SpawnStandIns(world::World& TargetWorld, world::EntityId Player, const SequenceDescription& Sequence) {
    for (const SequenceTrack& Track : Sequence.Tracks) {
        auto& Bindings = TargetWorld.Get<world::SequencePlayerComponent>(Player).Bindings;
        const auto Bound = Bindings.find(Track.Name);
        if (!Track.PreviewPrefab.IsSet() || (Bound != Bindings.end() && TargetWorld.Resolve(Bound->second).IsValid())) {
            continue;
        }
        const auto& Place = TargetWorld.Get<world::GlobalTransformComponent>(Player);
        Bindings.insert_or_assign(
            Track.Name,
            TargetWorld.GetCommands().SpawnPrefab(
                Track.PreviewPrefab,
                world::PrefabSpawnOptions{
                    .Position = Place.Position,
                    .Rotation = Place.Rotation,
                    .Name = std::string(Track.Name.GetText())
                }
            )
        );
    }
    TargetWorld.ApplyCommands();
    TargetWorld.SyncTransforms();
}

}  // namespace

std::optional<SequenceInfo> SequenceService::Describe(
    world::EntityId Player,
    const asset::AssetManager& Assets,
    const audio::AudioEngine& Audio
) const {
    const auto Found = Players.find(Player);
    if (Found == Players.end() || Found->second.Loaded == nullptr) {
        return std::nullopt;
    }
    SequenceInfo Info;
    const std::vector<SequenceTrack>& Tracks = Found->second.Loaded->Tracks;
    for (usize Index = 0; Index < Tracks.size(); ++Index) {
        const SequenceTrack& Track = Tracks[Index];
        const SequenceTrackCache& Cache = Found->second.Tracks[Index];
        SequenceTrackInfo& Out = Info.Tracks.emplace_back(SequenceTrackInfo{.Name = Track.Name, .Type = Track.Type});
        const asset::AnimationAssetPtr Clip = Cache.Clip.HoldsSlot() ? Assets.GetAnimation(Cache.Clip.Get()) : nullptr;
        if (Track.Type == SequenceTrackType::Audio) {
            if (Cache.Stream.IsValid()) {
                const f64 SoundSec =
                    static_cast<f64>(Audio.GetStreamLengthFrames(Cache.Stream)) / Audio.GetSampleRate();
                const f64 StartSec = -static_cast<f64>(Track.OffsetSec);
                Out.Spans.push_back(
                    {.StartSec = std::max(StartSec, 0.0),
                     .EndSec = std::max(StartSec + SoundSec, 0.0),
                     .Label = FileLabel(Track.Sound.GetPath())}
                );
            }
        } else if (!Track.Keys.empty()) {
            AddShots(ListKeyCuts(Track.Keys), static_cast<f64>(Track.Keys.back().TimeSec), Out.Spans);
        } else if (Clip != nullptr && Track.Type == SequenceTrackType::Camera) {
            AddShots(Clip->CutTimes, static_cast<f64>(Clip->DurationSec), Out.Spans);
        } else if (Clip != nullptr) {
            Out.Spans.push_back(
                {.EndSec = static_cast<f64>(Clip->DurationSec), .Label = FileLabel(Track.Clip.GetPath())}
            );
        }
        for (const SequenceTrackSpan& Span : Out.Spans) {
            Info.LengthSec = std::max(Info.LengthSec, Span.EndSec);
        }
    }
    return Info;
}

std::optional<SequenceInfo> Runtime::DescribeSequence(world::EntityId Player) const {
    return Self->Sequences.Describe(Player, Self->Assets, Self->Audio);
}

core::Result<void> Runtime::PreviewSequence(const core::Uuid& Player, std::optional<f64> TimeSec, bool Playing) {
    if (!Self->SimulationPaused || Self->PlayStart.Started || Self->Replay.IsRunning()) {
        return core::Fail(
            core::ErrorCode::Refused,
            "a sequence preview runs only while editing: stop play first (sim_stop)"
        );
    }
    if (TimeSec.has_value() && (!std::isfinite(*TimeSec) || *TimeSec < 0.0)) {
        return core::Fail(core::ErrorCode::InvalidData, "time_sec must be a time from 0");
    }
    world::World& World = Self->ActiveWorld;
    const world::EntityId Entity = World.FindEntityByUuid(Player);
    const auto* const Component = World.TryGet<world::SequencePlayerComponent>(Entity);
    if (Component == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("entity {} has no SequencePlayer", Player.ToString()));
    }
    const std::shared_ptr<const SequenceDescription> Sequence =
        Component->Sequence.IsSet() ? Self->Sequences.GetSequences().GetOrLoad(Component->Sequence.GetPath()) : nullptr;
    if (Sequence == nullptr) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("sequence '{}' did not load", Component->Sequence.GetPath())
        );
    }
    SpawnStandIns(World, Entity, *Sequence);
    World.SendRequest(
        world::SequencePlayRequest{
            .Target = World.MakeRef(Entity),
            .TimeSec = TimeSec.has_value() ? std::optional(static_cast<f32>(*TimeSec)) : std::nullopt,
            .Paused = !Playing,
        }
    );
    if (!Self->Preview.has_value()) {
        // The viewer camera keeps its lens while the shots change the game camera's.
        Self->ViewerCamera.FovY = Self->GameCameraFovY();
    }
    Self->Preview = Impl::SequencePreviewState{.Player = Player, .Playing = Playing, .SeekSec = TimeSec};
    return {};
}

std::optional<SequencePreview> Runtime::GetSequencePreview() const {
    if (!Self->Preview.has_value()) {
        return std::nullopt;
    }
    const Impl::SequencePreviewState& Preview = *Self->Preview;
    const world::World& World = Self->ActiveWorld;
    const auto* const Run = World.TryGet<world::SequencePlayerRuntimeComponent>(World.FindEntityByUuid(Preview.Player));
    const f64 ShownSec = Run != nullptr ? static_cast<f64>(Run->TimeSec) : 0.0;
    return SequencePreview{
        .Player = Preview.Player,
        .TimeSec = Preview.SeekSec.value_or(ShownSec),
        .Playing = Preview.Playing,
    };
}

// A sequence that ends gives its camera back. A preview stops one step earlier, so the last picture stays.
void Runtime::StopPreviewAtEnd(f64 StepSec) {
    if (!Self->Preview.has_value() || !Self->Preview->Playing || Self->Preview->SeekSec.has_value()) {
        return;
    }
    world::World& World = Self->ActiveWorld;
    const world::EntityId Player = World.FindEntityByUuid(Self->Preview->Player);
    const auto* const Run = std::as_const(World).TryGet<world::SequencePlayerRuntimeComponent>(Player);
    if (Run == nullptr) {
        Self->Preview->Playing = false;
        return;
    }
    if (!Run->ClipsReady || static_cast<f64>(Run->TimeSec) + StepSec < static_cast<f64>(Run->DurationSec)) {
        return;
    }
    World.SendRequest(
        world::SequencePlayRequest{.Target = World.MakeRef(Player), .TimeSec = Run->DurationSec, .Paused = true}
    );
    Self->Preview->Playing = false;
}

void Runtime::FinishPreviewSeek() {
    if (Self->Preview.has_value()) {
        Self->Preview->SeekSec.reset();
    }
}

void Runtime::EndPreviewBeforePlay() {
    if (!Self->Preview.has_value() || (Self->SimulationPaused && Self->PendingSimulationSteps == 0)) {
        return;
    }
    const bool Paused = Self->SimulationPaused;
    const u32 Steps = Self->PendingSimulationSteps;
    if (const core::Result<core::Json> Stopped = StopPlay(); !Stopped) {
        PLANA_LOG_ERROR("Play did not start after a sequence preview: {}", Stopped.error().Message);
        Self->SimulationPaused = true;
        Self->PendingSimulationSteps = 0;
        return;
    }
    Self->SimulationPaused = Paused;
    Self->PendingSimulationSteps = Steps;
}

}  // namespace plana::runtime
