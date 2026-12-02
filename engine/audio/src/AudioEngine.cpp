#include "plana/audio/AudioEngine.h"

#include <miniaudio.h>
#include <opus.h>

#include <algorithm>
#include <format>
#include <map>
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>

#include "PaudioSource.h"

namespace plana::audio {

namespace {

enum class StreamSource : u8 {
    Decoder,
    Pcm,
    Paudio,
};

// One open stream. Heap-allocated so the miniaudio objects, which point at each other and at the source bytes,
// never move.
struct StreamState {
    std::string Name;
    StreamSource Source = StreamSource::Pcm;
    std::vector<u8> EncodedBytes;
    std::vector<f32> PcmSamples;
    ma_decoder Decoder{};
    ma_audio_buffer Buffer{};
    std::unique_ptr<PaudioSource> Paudio;
    ma_sound Sound{};
    bool SourceReady = false;
    bool SoundReady = false;
    // A seek miniaudio applies on the next read; the cursor reports it until then.
    std::optional<u64> PendingSeek;

    StreamState() = default;
    StreamState(const StreamState&) = delete;
    StreamState& operator=(const StreamState&) = delete;
    StreamState(StreamState&&) = delete;
    StreamState& operator=(StreamState&&) = delete;

    ~StreamState() {
        if (SoundReady) {
            ma_sound_uninit(&Sound);
        }
        if (SourceReady) {
            if (Source == StreamSource::Decoder) {
                (void)ma_decoder_uninit(&Decoder);
            } else if (Source == StreamSource::Pcm) {
                ma_audio_buffer_uninit(&Buffer);
            }
        }
    }

    [[nodiscard]] ma_data_source* GetDataSource() noexcept {
        switch (Source) {
            case StreamSource::Decoder:
                return static_cast<ma_data_source*>(&Decoder);
            case StreamSource::Paudio:
                return static_cast<ma_data_source*>(Paudio.get());
            case StreamSource::Pcm:
                break;
        }
        return static_cast<ma_data_source*>(&Buffer);
    }
};

[[nodiscard]] std::string ResultText(ma_result Result) {
    return std::format("{} ({})", ma_result_description(Result), static_cast<int>(Result));
}

}  // namespace

struct AudioEngine::Impl {
    AudioEngineConfig Config{};
    ma_engine Engine{};
    bool Initialized = false;
    u32 NextStreamId = 1;
    // Ordered by handle so Inspect() lists streams in a stable order.
    std::map<u32, std::unique_ptr<StreamState>> Streams;
    std::vector<f32> DiscardBuffer;

    [[nodiscard]] StreamState* Find(AudioStreamHandle Handle) const {
        const auto Found = Streams.find(Handle.Value);
        return (Found != Streams.end()) ? Found->second.get() : nullptr;
    }

    // Attaches an ma_sound to a stream whose data source is ready and registers it.
    [[nodiscard]] AudioStreamHandle Register(std::unique_ptr<StreamState> NewStream, std::string& OutError) {
        // No pitch (the source is already at the engine rate) and no spatialization: a stream plays back
        // sample-exact.
        const ma_result Result = ma_sound_init_from_data_source(
            &Engine,
            NewStream->GetDataSource(),
            MA_SOUND_FLAG_NO_PITCH | MA_SOUND_FLAG_NO_SPATIALIZATION,
            nullptr,
            &NewStream->Sound
        );
        if (Result != MA_SUCCESS) {
            OutError = std::format(
                "audio stream '{}': ma_sound_init_from_data_source failed: {}",
                NewStream->Name,
                ResultText(Result)
            );
            return {};
        }
        NewStream->SoundReady = true;
        const AudioStreamHandle Handle{.Value = NextStreamId++};
        Streams.emplace(Handle.Value, std::move(NewStream));
        return Handle;
    }
};

AudioEngine::AudioEngine()
    : Self(std::make_unique<Impl>()) {}

AudioEngine::~AudioEngine() {
    Shutdown();
}

bool AudioEngine::Initialize(const AudioEngineConfig& Config, std::string& OutError) {
    if (Self->Initialized) {
        return true;
    }
    if (Config.SampleRate == 0u || Config.Channels == 0u || Config.Channels > MA_MAX_CHANNELS) {
        OutError = std::format("invalid audio config: {} Hz, {} channels", Config.SampleRate, Config.Channels);
        return false;
    }
    ma_engine_config EngineConfig = ma_engine_config_init();
    // Offline: the caller pulls every frame (ReadFrames). No device, no resource manager, no threads.
    EngineConfig.noDevice = MA_TRUE;
    EngineConfig.noAutoStart = MA_TRUE;
    EngineConfig.channels = Config.Channels;
    EngineConfig.sampleRate = Config.SampleRate;
    const ma_result Result = ma_engine_init(&EngineConfig, &Self->Engine);
    if (Result != MA_SUCCESS) {
        OutError = std::format("ma_engine_init failed: {}", ResultText(Result));
        return false;
    }
    Self->Config = Config;
    Self->NextStreamId = 1;
    Self->Initialized = true;
    return true;
}

void AudioEngine::Shutdown() {
    if (!Self->Initialized) {
        return;
    }
    Self->Streams.clear();
    ma_engine_uninit(&Self->Engine);
    Self->DiscardBuffer.clear();
    Self->Initialized = false;
}

bool AudioEngine::IsInitialized() const noexcept {
    return Self->Initialized;
}

u32 AudioEngine::GetSampleRate() const noexcept {
    return Self->Config.SampleRate;
}

u32 AudioEngine::GetChannels() const noexcept {
    return Self->Config.Channels;
}

AudioStreamHandle AudioEngine::OpenStreamFromMemory(
    std::vector<u8> EncodedBytes,
    std::string_view DebugName,
    std::string& OutError
) {
    if (!Self->Initialized) {
        OutError = "audio engine is not initialized";
        return {};
    }
    if (EncodedBytes.empty()) {
        OutError = std::format("audio stream '{}': no data", DebugName);
        return {};
    }
    auto NewStream = std::make_unique<StreamState>();
    NewStream->Name = std::string(DebugName);
    if (IsAssetContainer(EncodedBytes)) {
        NewStream->Source = StreamSource::Paudio;
        NewStream->Paudio = std::make_unique<PaudioSource>();
        if (!InitPaudioSource(std::move(EncodedBytes), *NewStream->Paudio, OutError)) {
            OutError = std::format("audio stream '{}': {}", DebugName, OutError);
            return {};
        }
        NewStream->SourceReady = true;
        return Self->Register(std::move(NewStream), OutError);
    }
    NewStream->Source = StreamSource::Decoder;
    NewStream->EncodedBytes = std::move(EncodedBytes);
    const ma_decoder_config DecoderConfig =
        ma_decoder_config_init(ma_format_f32, Self->Config.Channels, Self->Config.SampleRate);
    const ma_result Result = ma_decoder_init_memory(
        NewStream->EncodedBytes.data(),
        NewStream->EncodedBytes.size(),
        &DecoderConfig,
        &NewStream->Decoder
    );
    if (Result != MA_SUCCESS) {
        OutError = std::format("audio stream '{}': unsupported or corrupt data: {}", DebugName, ResultText(Result));
        return {};
    }
    NewStream->SourceReady = true;
    return Self->Register(std::move(NewStream), OutError);
}

AudioStreamHandle AudioEngine::OpenStreamFromPcm(
    std::vector<f32> InterleavedSamples,
    u32 Channels,
    std::string_view DebugName,
    std::string& OutError
) {
    if (!Self->Initialized) {
        OutError = "audio engine is not initialized";
        return {};
    }
    if (Channels == 0u || Channels > MA_MAX_CHANNELS || InterleavedSamples.empty() ||
        (InterleavedSamples.size() % Channels) != 0u) {
        OutError = std::format(
            "audio stream '{}': {} samples do not form whole {}-channel frames",
            DebugName,
            InterleavedSamples.size(),
            Channels
        );
        return {};
    }
    auto NewStream = std::make_unique<StreamState>();
    NewStream->Name = std::string(DebugName);
    NewStream->Source = StreamSource::Pcm;
    NewStream->PcmSamples = std::move(InterleavedSamples);
    const ma_audio_buffer_config BufferConfig = ma_audio_buffer_config_init(
        ma_format_f32,
        Channels,
        NewStream->PcmSamples.size() / Channels,
        NewStream->PcmSamples.data(),
        nullptr
    );
    const ma_result Result = ma_audio_buffer_init(&BufferConfig, &NewStream->Buffer);
    if (Result != MA_SUCCESS) {
        OutError = std::format("audio stream '{}': ma_audio_buffer_init failed: {}", DebugName, ResultText(Result));
        return {};
    }
    NewStream->SourceReady = true;
    return Self->Register(std::move(NewStream), OutError);
}

void AudioEngine::CloseStream(AudioStreamHandle Stream) {
    (void)Self->Streams.erase(Stream.Value);
}

bool AudioEngine::Play(AudioStreamHandle Stream) {
    StreamState* const Found = Self->Find(Stream);
    return Found != nullptr && ma_sound_start(&Found->Sound) == MA_SUCCESS;
}

bool AudioEngine::Pause(AudioStreamHandle Stream) {
    StreamState* const Found = Self->Find(Stream);
    return Found != nullptr && ma_sound_stop(&Found->Sound) == MA_SUCCESS;
}

bool AudioEngine::SeekToFrame(AudioStreamHandle Stream, u64 Frame) {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr || ma_sound_seek_to_pcm_frame(&Found->Sound, Frame) != MA_SUCCESS) {
        return false;
    }
    // ma_sound reads its source in blocks and keeps the unplayed rest of a block in a processing cache, which a
    // seek does not drop (miniaudio 0.11). Drop it here, or up to one block of the old position would play
    // after the seek. Mixing runs on the caller's thread only, so nothing reads the cache concurrently.
    Found->Sound.processingCacheFramesRemaining = 0;
    Found->PendingSeek = Frame;
    return true;
}

bool AudioEngine::IsPlaying(AudioStreamHandle Stream) const {
    const StreamState* const Found = Self->Find(Stream);
    return Found != nullptr && ma_sound_is_playing(&Found->Sound) == MA_TRUE;
}

u64 AudioEngine::GetStreamCursorFrames(AudioStreamHandle Stream) const {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr) {
        return 0;
    }
    if (Found->PendingSeek.has_value()) {
        return *Found->PendingSeek;
    }
    // The source has been read ahead by the frames still waiting in the sound's processing cache.
    ma_uint64 Cursor = 0;
    (void)ma_data_source_get_cursor_in_pcm_frames(Found->GetDataSource(), &Cursor);
    return Cursor - std::min<ma_uint64>(Cursor, Found->Sound.processingCacheFramesRemaining);
}

u64 AudioEngine::GetStreamLengthFrames(AudioStreamHandle Stream) const {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr) {
        return 0;
    }
    ma_uint64 Length = 0;
    (void)ma_data_source_get_length_in_pcm_frames(Found->GetDataSource(), &Length);
    return Length;
}

usize AudioEngine::GetStreamCount() const noexcept {
    return Self->Streams.size();
}

u64 AudioEngine::ReadFrames(u32 FrameCount, std::span<f32> Out) {
    if (!Self->Initialized || FrameCount == 0u) {
        return 0;
    }
    const usize Samples = static_cast<usize>(FrameCount) * Self->Config.Channels;
    f32* Target = Out.data();
    if (Out.size() < Samples) {
        Self->DiscardBuffer.resize(Samples);
        Target = Self->DiscardBuffer.data();
    }
    ma_uint64 FramesRead = 0;
    (void)ma_engine_read_pcm_frames(&Self->Engine, Target, FrameCount, &FramesRead);
    // The node graph always produces the requested frames (silence when nothing plays); keep the clock exact
    // even if a read comes up short.
    if (FramesRead < FrameCount) {
        std::fill(Target + (FramesRead * Self->Config.Channels), Target + Samples, 0.0f);
        (void)ma_engine_set_time_in_pcm_frames(
            &Self->Engine,
            ma_engine_get_time_in_pcm_frames(&Self->Engine) + (FrameCount - FramesRead)
        );
    }
    for (auto& [Id, Entry] : Self->Streams) {
        Entry->PendingSeek.reset();
    }
    return FrameCount;
}

u64 AudioEngine::GetClockFrames() const noexcept {
    return Self->Initialized ? ma_engine_get_time_in_pcm_frames(&Self->Engine) : 0u;
}

nlohmann::json AudioEngine::Inspect() const {
    nlohmann::json Streams = nlohmann::json::array();
    for (const auto& [Id, Entry] : Self->Streams) {
        const AudioStreamHandle Handle{.Value = Id};
        Streams.push_back({
            {"handle", Id},
            {"name", Entry->Name},
            {"source",
             Entry->Source == StreamSource::Paudio ? "paudio"
                                                   : (Entry->Source == StreamSource::Decoder ? "decoder" : "pcm")},
            {"playing", IsPlaying(Handle)},
            {"cursor_frames", GetStreamCursorFrames(Handle)},
            {"length_frames", GetStreamLengthFrames(Handle)},
        });
    }
    return nlohmann::json{
        {"subsystem", "plana::audio::AudioEngine"},
        {"initialized", Self->Initialized},
        {"backend", std::format("miniaudio {}", MA_VERSION_STRING)},
        {"codec", opus_get_version_string()},
        {"output", "offline"},
        {"device_open", false},
        {"sample_rate", Self->Config.SampleRate},
        {"channels", Self->Config.Channels},
        {"clock_frames", GetClockFrames()},
        {"streams", std::move(Streams)},
    };
}

}  // namespace plana::audio
