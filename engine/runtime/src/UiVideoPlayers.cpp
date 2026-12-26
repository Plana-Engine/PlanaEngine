#include "UiVideoPlayers.h"

#include <algorithm>
#include <array>
#include <memory>
#include <string>
#include <utility>

#include "plana/audio/AudioEngine.h"
#include "plana/core/Log.h"
#include "plana/video/VideoClip.h"
#include "plana/video/VideoDecoder.h"

namespace plana::runtime {

namespace {

constexpr u64 MicrosecondsPerSecond = 1'000'000;

}  // namespace

struct UiVideoPlayers::Player {
    std::string Video;
    std::unique_ptr<video::VideoClip> Clip;
    std::unique_ptr<video::VideoDecoder> Decoder;
    audio::AudioStreamHandle Sound{};
    std::array<u32, 3> Planes{core::UiNoTexture, core::UiNoTexture, core::UiNoTexture};
    u64 LastCursorFrames = 0;
    bool HasUploaded = false;
    bool Ended = false;
    bool Failed = false;
    bool ShownThisFrame = true;
};

UiVideoPlayers::UiVideoPlayers(audio::AudioEngine& InAudio, UiVideoTextures InTextures, UiVideoReader InReadVideo)
    : Audio(InAudio)
    , Textures(std::move(InTextures))
    , ReadVideo(std::move(InReadVideo)) {}

UiVideoPlayers::~UiVideoPlayers() {
    for (auto& [Key, Playing] : Players) {
        Stop(Playing);
    }
}

void UiVideoPlayers::Stop(Player& Stopped) {
    if (Stopped.Sound.IsValid()) {
        Audio.CloseStream(Stopped.Sound);
        Stopped.Sound = {};
    }
    for (u32& Plane : Stopped.Planes) {
        if (Plane != core::UiNoTexture) {
            Textures.Destroy(Plane);
            Plane = core::UiNoTexture;
        }
    }
}

core::Result<void> UiVideoPlayers::Start(Player& Playing, bool Loop) {
    core::Result<std::vector<u8>> Bytes = ReadVideo(Playing.Video);
    if (!Bytes) {
        return core::Fail(std::move(Bytes).error());
    }
    core::Result<video::VideoClip> Clip = video::VideoClip::Read(*std::move(Bytes));
    if (!Clip) {
        return core::Fail(std::move(Clip).error());
    }
    Playing.Clip = std::make_unique<video::VideoClip>(*std::move(Clip));
    Playing.Decoder = std::make_unique<video::VideoDecoder>();
    if (core::Result<void> Opened = Playing.Decoder->Open(*Playing.Clip); !Opened) {
        return Opened;
    }
    const std::span<const u8> SoundBytes = Playing.Clip->GetSoundBytes();
    const core::Result<audio::AudioStreamHandle> Sound = Audio.OpenStreamFromMemory(
        std::vector<u8>(SoundBytes.begin(), SoundBytes.end()),
        audio::SoundCategory::Effects,
        Playing.Video
    );
    if (!Sound) {
        return core::Fail(Sound.error());
    }
    Playing.Sound = *Sound;
    Audio.SetStreamLooping(Playing.Sound, Loop);
    Audio.Play(Playing.Sound);
    const u32 Width = Playing.Clip->GetHeader().Width;
    const u32 Height = Playing.Clip->GetHeader().Height;
    Playing.Planes = {
        Textures.Create(Width, Height),
        Textures.Create(Width / 2u, Height / 2u),
        Textures.Create(Width / 2u, Height / 2u),
    };
    if (std::ranges::contains(Playing.Planes, core::UiNoTexture)) {
        return core::Fail(core::ErrorCode::Refused, "the GPU gave no texture");
    }
    return {};
}

// The sound is the clock of the picture.
u64 UiVideoPlayers::AdvanceClock(Player& Playing, const ui::UiVideoPlayOptions& Shown) {
    const u64 Cursor = Audio.GetStreamCursorFrames(Playing.Sound);
    if (Cursor < Playing.LastCursorFrames) {
        Playing.Decoder->Restart();
    }
    Playing.LastCursorFrames = Cursor;
    if (!Shown.Loop && !Playing.Ended && Audio.IsAtEnd(Playing.Sound)) {
        Playing.Ended = true;
        if (!Shown.FinishedAction.IsEmpty()) {
            FinishedActions.push_back(Shown.FinishedAction);
        }
    }
    return Playing.Ended ? Playing.Clip->GetHeader().DurationMicroseconds
                         : Cursor * MicrosecondsPerSecond / Audio.GetSampleRate();
}

core::Result<void> UiVideoPlayers::ShowPictureAt(Player& Playing, u64 TimeMicroseconds) {
    const core::Result<bool> Changed = Playing.Decoder->AdvanceTo(TimeMicroseconds);
    if (!Changed) {
        return core::Fail(Changed.error());
    }
    if (!*Changed) {
        return {};
    }
    const video::VideoPicture Picture = Playing.Decoder->GetPicture();
    const bool Uploaded = Textures.Upload(Playing.Planes[0], Picture.Luma) &&
        Textures.Upload(Playing.Planes[1], Picture.ChromaBlue) && Textures.Upload(Playing.Planes[2], Picture.ChromaRed);
    if (!Uploaded) {
        PLANA_LOG_WARN("Video '{}': a picture upload failed; the last one stays", Playing.Video);
    }
    Playing.HasUploaded = Playing.HasUploaded || Uploaded;
    return {};
}

std::optional<ui::UiVideoFrame> UiVideoPlayers::Show(const ui::UiVideoPlayOptions& Shown) {
    const auto [Found, IsNew] = Players.try_emplace(Shown.NodeKey);
    Player& Playing = Found->second;
    const bool Starts = IsNew || Playing.Video != Shown.Video;
    if (Starts) {
        Stop(Playing);
        Playing = Player{.Video = std::string(Shown.Video)};
    }
    Playing.ShownThisFrame = true;
    if (Playing.Failed) {
        return std::nullopt;
    }
    core::Result<void> Played = Starts ? Start(Playing, Shown.Loop) : core::Result<void>{};
    if (Played) {
        Played = ShowPictureAt(Playing, AdvanceClock(Playing, Shown));
    }
    if (!Played) {
        PLANA_LOG_WARN("Video '{}' does not play: {}", Playing.Video, Played.error().Message);
        Stop(Playing);
        Playing.Failed = true;
        return std::nullopt;
    }
    if (!Playing.HasUploaded) {
        return std::nullopt;
    }
    return ui::UiVideoFrame{
        .LumaTextureIndex = Playing.Planes[0],
        .Chroma = core::UiVideoPlanes{
            .ChromaBlueTextureIndex = Playing.Planes[1],
            .ChromaRedTextureIndex = Playing.Planes[2],
        },
    };
}

std::vector<core::StringId> UiVideoPlayers::EndFrame() {
    for (auto It = Players.begin(); It != Players.end();) {
        if (!It->second.ShownThisFrame) {
            Stop(It->second);
            It = Players.erase(It);
            continue;
        }
        It->second.ShownThisFrame = false;
        ++It;
    }
    return std::exchange(FinishedActions, {});
}

usize UiVideoPlayers::GetPlayingCount() const noexcept {
    return Players.size();
}

}  // namespace plana::runtime
