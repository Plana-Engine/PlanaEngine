#pragma once

// Plays the videos that UI VideoNodes show (ui::UiVideoPlayer). Each Node gets a VideoDecoder, the video's sound as
// an audio stream, and three plane textures. The picture follows the sound's cursor, which the fixed-tick audio mix
// advances, so picture and sound stay together and both stop while the game is paused.

#include <functional>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::audio {
class AudioEngine;
}  // namespace plana::audio

namespace plana::runtime {

// The renderer's UI textures (8-bit, one channel); tests pass fakes.
struct UiVideoTextures {
    std::function<u32(u32 Width, u32 Height)> Create;
    std::function<bool(u32 TextureIndex, std::span<const u8> Pixels)> Upload;
    std::function<void(u32 TextureIndex)> Destroy;
};

using UiVideoReader = std::function<core::Result<std::vector<u8>>(std::string_view VideoKey)>;

class UiVideoPlayers {
public:
    UiVideoPlayers(audio::AudioEngine& InAudio, UiVideoTextures InTextures, UiVideoReader InReadVideo);
    ~UiVideoPlayers();

    UiVideoPlayers(const UiVideoPlayers&) = delete;
    UiVideoPlayers& operator=(const UiVideoPlayers&) = delete;

    [[nodiscard]] std::optional<ui::UiVideoFrame> Show(const ui::UiVideoShow& Shown);

    // Ends a UI frame: stops the videos no Node showed in it and returns the FinishedActions of videos that ended.
    [[nodiscard]] std::vector<core::StringId> EndFrame();

    [[nodiscard]] usize GetPlayingCount() const noexcept;

private:
    struct Player;

    void Stop(Player& Stopped);

    audio::AudioEngine& Audio;
    UiVideoTextures Textures;
    UiVideoReader ReadVideo;
    std::unordered_map<u64, Player> Players;
    std::vector<core::StringId> FinishedActions;
};

}  // namespace plana::runtime
