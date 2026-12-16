#include "UiVideoPlayers.h"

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
    // Luma, chroma blue, chroma red.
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

std::optional<ui::UiVideoFrame> UiVideoPlayers::Show(const ui::UiVideoShow& Shown) {
    auto [Found, Started] = Players.try_emplace(Shown.NodeKey);
    Player& Playing = Found->second;
    Playing.ShownThisFrame = true;
    if (!Started && Playing.Video != Shown.Video) {
        Stop(Playing);
        Playing = Player{};
        Started = true;
    }
    const auto Fail = [&](const core::Error& Error) -> std::optional<ui::UiVideoFrame> {
        PLANA_LOG_WARN(Runtime, "Video '{}' does not play: {}", Playing.Video, Error.Message);
        Stop(Playing);
        Playing.Failed = true;
        return std::nullopt;
    };
    if (Started) {
        Playing.Video = Shown.Video;
        core::Result<std::vector<u8>> Bytes = ReadVideo(Shown.Video);
        if (!Bytes) {
            return Fail(Bytes.error());
        }
        core::Result<video::VideoClip> Clip = video::VideoClip::Read(std::move(*Bytes));
        if (!Clip) {
            return Fail(Clip.error());
        }
        Playing.Clip = std::make_unique<video::VideoClip>(std::move(*Clip));
        Playing.Decoder = std::make_unique<video::VideoDecoder>();
        if (core::Result<void> Opened = Playing.Decoder->Open(*Playing.Clip); !Opened) {
            return Fail(Opened.error());
        }
        const std::span<const u8> SoundBytes = Playing.Clip->GetSoundBytes();
        core::Result<audio::AudioStreamHandle> Sound =
            Audio.OpenStreamFromMemory(std::vector<u8>(SoundBytes.begin(), SoundBytes.end()), Playing.Video);
        if (!Sound) {
            return Fail(Sound.error());
        }
        Playing.Sound = *Sound;
        (void)Audio.SetStreamLooping(Playing.Sound, Shown.Loop);
        (void)Audio.Play(Playing.Sound);
        const u32 Width = Playing.Clip->GetHeader().Width;
        const u32 Height = Playing.Clip->GetHeader().Height;
        Playing.Planes = {
            Textures.Create(Width, Height),
            Textures.Create(Width / 2u, Height / 2u),
            Textures.Create(Width / 2u, Height / 2u),
        };
        for (const u32 Plane : Playing.Planes) {
            if (Plane == core::UiNoTexture) {
                return Fail(core::Error{.Code = core::ErrorCode::Refused, .Message = "the GPU gave no texture"});
            }
        }
    }
    if (Playing.Failed) {
        return std::nullopt;
    }

    const u64 Cursor = Audio.GetStreamCursorFrames(Playing.Sound);
    if (Cursor < Playing.LastCursorFrames) {
        Playing.Decoder->Restart();
    }
    Playing.LastCursorFrames = Cursor;
    u64 TimeMicroseconds = Cursor * MicrosecondsPerSecond / Audio.GetSampleRate();
    if (!Shown.Loop && !Playing.Ended && Audio.IsAtEnd(Playing.Sound)) {
        Playing.Ended = true;
        if (!Shown.FinishedAction.IsEmpty()) {
            FinishedActions.push_back(Shown.FinishedAction);
        }
    }
    if (Playing.Ended) {
        TimeMicroseconds = Playing.Clip->GetHeader().DurationMicroseconds;
    }
    const core::Result<bool> Changed = Playing.Decoder->AdvanceTo(TimeMicroseconds);
    if (!Changed) {
        return Fail(Changed.error());
    }
    if (*Changed) {
        const video::VideoPicture Picture = Playing.Decoder->GetPicture();
        const bool Uploaded = Textures.Upload(Playing.Planes[0], Picture.Luma) &&
            Textures.Upload(Playing.Planes[1], Picture.ChromaBlue) &&
            Textures.Upload(Playing.Planes[2], Picture.ChromaRed);
        if (!Uploaded) {
            PLANA_LOG_WARN(Runtime, "Video '{}': a picture upload failed; the last one stays", Playing.Video);
        }
        Playing.HasUploaded = Playing.HasUploaded || Uploaded;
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
