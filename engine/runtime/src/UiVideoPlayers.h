#pragma once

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

    [[nodiscard]] std::optional<ui::UiVideoFrame> Show(const ui::UiVideoPlayOptions& Shown);

    std::vector<core::StringId> EndFrame();

    [[nodiscard]] usize GetPlayingCount() const noexcept;

private:
    struct Player;

    [[nodiscard]] core::Result<void> Start(Player& Playing, bool Loop);
    [[nodiscard]] u64 AdvanceClock(Player& Playing, const ui::UiVideoPlayOptions& Shown);
    [[nodiscard]] core::Result<void> ShowPictureAt(Player& Playing, u64 TimeMicroseconds);
    void Stop(Player& Stopped);

    audio::AudioEngine& Audio;
    UiVideoTextures Textures;
    UiVideoReader ReadVideo;
    std::unordered_map<u64, Player> Players;
    std::vector<core::StringId> FinishedActions;
};

}  // namespace plana::runtime
