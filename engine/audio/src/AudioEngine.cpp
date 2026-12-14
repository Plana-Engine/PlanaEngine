#include "plana/audio/AudioEngine.h"

#include <miniaudio.h>
#include <opus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <utility>

#include "OutputRing.h"
#include "PaudioSource.h"
#include "Reverb.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Json.h"

// AudioEngine reads and writes miniaudio's private ma_sound fields processingCacheFramesRemaining and seekTarget
// (SeekToFrame, GetStreamCursorFrames, the mix loop): no public API exposes them. A miniaudio update can rename them
// or change what they mean, so a version change stops here: check those three places, then update the version.
static_assert(
    MA_VERSION_MAJOR == 0 && MA_VERSION_MINOR == 11 && MA_VERSION_REVISION == 26,
    "miniaudio version changed: re-check the private ma_sound fields AudioEngine.cpp uses"
);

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
    // A low-pass filter between the sound and the engine's output, made by the first SetStreamLowPass.
    ma_lpf_node LowPass{};
    f32 LowPassCutoffHz = 0.0f;
    bool SourceReady = false;
    bool SoundReady = false;
    bool LowPassReady = false;
    // Plays through the effects bus (its room reverb) instead of straight to the output.
    bool ToEffects = false;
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
        if (LowPassReady) {
            ma_lpf_node_uninit(&LowPass, nullptr);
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

// The effects bus: a miniaudio node (ma_node_base first, as miniaudio requires) that adds the room reverb.
struct EffectsNode {
    ma_node_base Base{};
    Reverb* Room = nullptr;
};

void ProcessEffects(
    ma_node* Node,
    const float** FramesIn,
    ma_uint32* /*FrameCountIn*/,
    float** FramesOut,
    ma_uint32* FrameCountOut
) {
    auto* const Effects = static_cast<EffectsNode*>(Node);
    // With nothing attached miniaudio passes no input (MA_NODE_FLAG_ALLOW_NULL_INPUT).
    Effects->Room->Process(FramesIn != nullptr ? FramesIn[0] : nullptr, FramesOut[0], *FrameCountOut);
}

ma_node_vtable EffectsVtable{
    .onProcess = ProcessEffects,
    .onGetRequiredInputFrameCount = nullptr,
    .inputBusCount = 1,
    .outputBusCount = 1,
    .flags = MA_NODE_FLAG_CONTINUOUS_PROCESSING | MA_NODE_FLAG_ALLOW_NULL_INPUT,
};

[[nodiscard]] std::string ResultText(ma_result Result) {
    return std::format("{} ({})", ma_result_description(Result), static_cast<i32>(Result));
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
    std::unique_ptr<Reverb> Room;
    EffectsNode Effects{};
    bool EffectsReady = false;

    // Output ring. The counters other than OverflowFrames are written by the consumer thread.
    OutputRing Ring;
    bool RingEnabled = false;
    std::atomic<u64> PlayedFrames{0};
    std::atomic<u64> UnderrunFrames{0};
    u64 OverflowFrames = 0;
    bool OutputSuspended = false;
    u64 RefillFrames = 0;
#if !defined(MA_NO_DEVICE_IO)
    // ma_device_init fills it; allocated only while a device is open.
    std::unique_ptr<ma_device> Device;
#endif
    bool DeviceRunning = false;

    // Where a stream's chain (its low-pass, else its sound) ends: the effects bus or the output.
    [[nodiscard]] ma_node* OutputOf(const StreamState& Stream) {
        return Stream.ToEffects ? static_cast<ma_node*>(&Effects) : ma_engine_get_endpoint(&Engine);
    }

    [[nodiscard]] StreamState* Find(AudioStreamHandle Handle) const {
        const auto Found = Streams.find(Handle.Value);
        return (Found != Streams.end()) ? Found->second.get() : nullptr;
    }

    // Attaches an ma_sound to a stream whose data source is ready and registers it.
    [[nodiscard]] core::Result<AudioStreamHandle> Register(std::unique_ptr<StreamState> NewStream) {
        // No pitch (every source runs at the engine rate: .paudio only opens on a 48 kHz engine, decoders are
        // created at the engine rate) and no spatialization: a stream plays back sample-exact.
        const ma_result Result = ma_sound_init_from_data_source(
            &Engine,
            NewStream->GetDataSource(),
            MA_SOUND_FLAG_NO_PITCH | MA_SOUND_FLAG_NO_SPATIALIZATION,
            nullptr,
            &NewStream->Sound
        );
        if (Result != MA_SUCCESS) {
            return core::Fail(
                core::ErrorCode::Internal,
                std::format(
                    "audio stream '{}': ma_sound_init_from_data_source failed: {}",
                    NewStream->Name,
                    ResultText(Result)
                )
            );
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

core::Result<void> AudioEngine::Initialize(const AudioEngineConfig& Config) {
    if (Self->Initialized) {
        return {};
    }
    if (Config.SampleRate == 0u || Config.Channels == 0u || Config.Channels > MA_MAX_CHANNELS) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("invalid audio config: {} Hz, {} channels", Config.SampleRate, Config.Channels)
        );
    }
    ma_engine_config EngineConfig = ma_engine_config_init();
    // Offline: the caller pulls every frame (ReadFrames). No device, no resource manager, no threads.
    EngineConfig.noDevice = MA_TRUE;
    EngineConfig.noAutoStart = MA_TRUE;
    EngineConfig.channels = Config.Channels;
    EngineConfig.sampleRate = Config.SampleRate;
    const ma_result Result = ma_engine_init(&EngineConfig, &Self->Engine);
    if (Result != MA_SUCCESS) {
        return core::Fail(core::ErrorCode::Internal, std::format("ma_engine_init failed: {}", ResultText(Result)));
    }
    Self->Config = Config;
    Self->NextStreamId = 1;
    Self->Room = std::make_unique<Reverb>(Config.SampleRate, Config.Channels);
    const std::array<ma_uint32, 1> BusChannels = {Config.Channels};
    ma_node_config NodeConfig = ma_node_config_init();
    NodeConfig.vtable = &EffectsVtable;
    NodeConfig.pInputChannels = BusChannels.data();
    NodeConfig.pOutputChannels = BusChannels.data();
    Self->Effects.Room = Self->Room.get();
    if (const ma_result NodeResult =
            ma_node_init(ma_engine_get_node_graph(&Self->Engine), &NodeConfig, nullptr, &Self->Effects);
        NodeResult != MA_SUCCESS) {
        ma_engine_uninit(&Self->Engine);
        return core::Fail(core::ErrorCode::Internal, std::format("effects bus: {}", ResultText(NodeResult)));
    }
    Self->EffectsReady = true;
    (void)ma_node_attach_output_bus(&Self->Effects, 0, ma_engine_get_endpoint(&Self->Engine), 0);
    Self->Initialized = true;
    return {};
}

void AudioEngine::Shutdown() {
    if (!Self->Initialized) {
        return;
    }
    StopDevice();
    DisableOutputRing();
    Self->Streams.clear();
    if (Self->EffectsReady) {
        ma_node_uninit(&Self->Effects, nullptr);
        Self->EffectsReady = false;
    }
    ma_engine_uninit(&Self->Engine);
    Self->Room.reset();
    Self->DiscardBuffer.clear();
    Self->Initialized = false;
}

bool AudioEngine::IsInitialized() const noexcept {
    return Self->Initialized;
}

u32 AudioEngine::GetSampleRate() const noexcept {
    return Self->Config.SampleRate;
}

core::Result<AudioStreamHandle> AudioEngine::OpenStreamFromMemory(
    std::vector<u8> EncodedBytes,
    std::string_view DebugName
) {
    if (!Self->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "audio engine is not initialized");
    }
    if (EncodedBytes.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("audio stream '{}': no data", DebugName));
    }
    auto NewStream = std::make_unique<StreamState>();
    NewStream->Name = std::string(DebugName);
    if (IsAssetContainer(EncodedBytes)) {
        // .paudio is always 48 kHz and plays without resampling, so it needs an engine at that rate.
        if (Self->Config.SampleRate != core::AudioSampleRateHz) {
            return core::Fail(
                core::ErrorCode::Unsupported,
                std::format(
                    "audio stream '{}': .paudio is {} Hz but the audio engine runs at {} Hz",
                    DebugName,
                    core::AudioSampleRateHz,
                    Self->Config.SampleRate
                )
            );
        }
        NewStream->Source = StreamSource::Paudio;
        NewStream->Paudio = std::make_unique<PaudioSource>();
        if (const core::Result<void> Opened = InitializePaudioSource(std::move(EncodedBytes), *NewStream->Paudio);
            !Opened) {
            return core::Fail(Opened.error().WithContext(std::format("audio stream '{}'", DebugName)));
        }
        NewStream->SourceReady = true;
        return Self->Register(std::move(NewStream));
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
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("audio stream '{}': unsupported or corrupt data: {}", DebugName, ResultText(Result))
        );
    }
    NewStream->SourceReady = true;
    return Self->Register(std::move(NewStream));
}

core::Result<AudioStreamHandle> AudioEngine::OpenStreamFromPcm(
    std::vector<f32> InterleavedSamples,
    u32 Channels,
    std::string_view DebugName
) {
    if (!Self->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "audio engine is not initialized");
    }
    if (Channels == 0u || Channels > MA_MAX_CHANNELS || InterleavedSamples.empty() ||
        (InterleavedSamples.size() % Channels) != 0u) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "audio stream '{}': {} samples do not form whole {}-channel frames",
                DebugName,
                InterleavedSamples.size(),
                Channels
            )
        );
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
        return core::Fail(
            core::ErrorCode::Internal,
            std::format("audio stream '{}': ma_audio_buffer_init failed: {}", DebugName, ResultText(Result))
        );
    }
    NewStream->SourceReady = true;
    return Self->Register(std::move(NewStream));
}

void AudioEngine::CloseStream(AudioStreamHandle Stream) {
    (void)Self->Streams.erase(Stream.Value);
}

bool AudioEngine::Play(AudioStreamHandle Stream, u64 DelayFrames) {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr) {
        return false;
    }
    // Always set the start time, so a delay from an earlier Play never lingers.
    ma_sound_set_start_time_in_pcm_frames(&Found->Sound, ma_engine_get_time_in_pcm_frames(&Self->Engine) + DelayFrames);
    return ma_sound_start(&Found->Sound) == MA_SUCCESS;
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

bool AudioEngine::IsAtEnd(AudioStreamHandle Stream) const {
    const StreamState* const Found = Self->Find(Stream);
    return Found != nullptr && ma_sound_at_end(&Found->Sound) == MA_TRUE;
}

bool AudioEngine::SetStreamMix(AudioStreamHandle Stream, f32 Gain, f32 Pan) {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr) {
        return false;
    }
    ma_sound_set_volume(&Found->Sound, Gain);
    ma_sound_set_pan(&Found->Sound, Pan);
    return true;
}

bool AudioEngine::SetStreamLowPass(AudioStreamHandle Stream, f32 CutoffHz) {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr || !(CutoffHz > 0.0f)) {
        return false;
    }
    // Below the Nyquist frequency, where the filter is defined.
    const f64 Cutoff = std::min<f64>(CutoffHz, 0.45 * static_cast<f64>(Self->Config.SampleRate));
    ma_lpf_node_config Config = ma_lpf_node_config_init(Self->Config.Channels, Self->Config.SampleRate, Cutoff, 2u);
    if (!Found->LowPassReady) {
        ma_node_graph* const Graph = ma_engine_get_node_graph(&Self->Engine);
        if (ma_lpf_node_init(Graph, &Config, nullptr, &Found->LowPass) != MA_SUCCESS) {
            return false;
        }
        Found->LowPassReady = true;
        (void)ma_node_attach_output_bus(&Found->LowPass, 0, Self->OutputOf(*Found), 0);
        (void)ma_node_attach_output_bus(&Found->Sound, 0, &Found->LowPass, 0);
    } else if (ma_lpf_node_reinit(&Config.lpf, &Found->LowPass) != MA_SUCCESS) {
        return false;
    }
    Found->LowPassCutoffHz = static_cast<f32>(Cutoff);
    return true;
}

bool AudioEngine::SetStreamThroughEffects(AudioStreamHandle Stream) {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr) {
        return false;
    }
    Found->ToEffects = true;
    ma_node* const Last = Found->LowPassReady ? static_cast<ma_node*>(&Found->LowPass) : &Found->Sound;
    return ma_node_attach_output_bus(Last, 0, Self->OutputOf(*Found), 0) == MA_SUCCESS;
}

bool AudioEngine::SetStreamLooping(AudioStreamHandle Stream, bool Looping) {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr) {
        return false;
    }
    ma_sound_set_looping(&Found->Sound, Looping ? MA_TRUE : MA_FALSE);
    return true;
}

void AudioEngine::SetEffectsReverb(f32 DecaySec, f32 WetGain) {
    if (Self->Room != nullptr) {
        Self->Room->SetParams(DecaySec, WetGain);
    }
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
    // miniaudio applies a seek when it next processes the sound; a sound waiting for its start time keeps it pending.
    for (auto& [Id, Entry] : Self->Streams) {
        if (Entry->Sound.seekTarget == ~ma_uint64{0}) {
            Entry->PendingSeek.reset();
        }
    }
    if (Self->RingEnabled && !Self->OutputSuspended) {
        const u64 Queued = Self->Ring.Write(std::span<const f32>(Target, Samples), FrameCount);
        Self->OverflowFrames += FrameCount - Queued;
    }
    return FrameCount;
}

void AudioEngine::EnableOutputRing(u32 CapacityFrames) {
    if (Self->DeviceRunning) {
        return;  // The callback is reading the ring; StopDevice first.
    }
    Self->Ring.Reset(CapacityFrames, Self->Config.Channels);
    Self->RingEnabled = true;
    Self->PlayedFrames.store(0, std::memory_order_relaxed);
    Self->UnderrunFrames.store(0, std::memory_order_relaxed);
    Self->OverflowFrames = 0;
    Self->OutputSuspended = false;
    Self->RefillFrames = 0;
}

void AudioEngine::DisableOutputRing() {
    StopDevice();
    Self->RingEnabled = false;
}

u64 AudioEngine::PullOutputFrames(u32 FrameCount, std::span<f32> Out) {
    const u32 Channels = std::max(1u, Self->Config.Channels);
    const u64 Fit = std::min(static_cast<u64>(FrameCount), static_cast<u64>(Out.size() / Channels));
    const u64 Got = Self->RingEnabled ? Self->Ring.Read(Out, Fit) : 0u;
    std::fill(
        Out.begin() + static_cast<std::ptrdiff_t>(Got * Channels),
        Out.begin() + static_cast<std::ptrdiff_t>(Fit * Channels),
        0.0f
    );
    Self->PlayedFrames.fetch_add(Fit, std::memory_order_relaxed);
    Self->UnderrunFrames.fetch_add(Fit - Got, std::memory_order_relaxed);
    return Got;
}

u64 AudioEngine::GetOutputBufferedFrames() const noexcept {
    return Self->RingEnabled ? Self->Ring.GetBufferedFrames() : 0u;
}

u64 AudioEngine::GetOutputPlayedFrames() const noexcept {
    return Self->PlayedFrames.load(std::memory_order_relaxed);
}

u64 AudioEngine::GetOutputUnderrunFrames() const noexcept {
    return Self->UnderrunFrames.load(std::memory_order_relaxed);
}

u64 AudioEngine::GetOutputOverflowFrames() const noexcept {
    return Self->OverflowFrames;
}

void AudioEngine::SetOutputSuspended(bool Suspended, u32 RefillFrames) {
    if (Suspended == Self->OutputSuspended) {
        return;
    }
    Self->OutputSuspended = Suspended;
    if (Suspended || !Self->RingEnabled) {
        return;
    }
    const u64 Buffered = Self->Ring.GetBufferedFrames();
    if (Buffered >= RefillFrames) {
        return;
    }
    const u64 Missing = std::min<u64>(RefillFrames - Buffered, Self->Ring.GetCapacityFrames());
    const std::vector<f32> Silence(static_cast<usize>(Missing) * Self->Config.Channels, 0.0f);
    Self->RefillFrames += Self->Ring.Write(Silence, Missing);
}

bool AudioEngine::IsOutputSuspended() const noexcept {
    return Self->OutputSuspended;
}

u64 AudioEngine::GetOutputRefillFrames() const noexcept {
    return Self->RefillFrames;
}

#if !defined(MA_NO_DEVICE_IO)
namespace {

void DeviceDataCallback(ma_device* Device, void* Output, const void* /*Input*/, ma_uint32 FrameCount) {
    auto* const Engine = static_cast<AudioEngine*>(Device->pUserData);
    const usize Samples = static_cast<usize>(FrameCount) * Device->playback.channels;
    (void)Engine->PullOutputFrames(FrameCount, std::span<f32>(static_cast<f32*>(Output), Samples));
}

}  // namespace
#endif

core::Result<void> AudioEngine::StartDevice(u32 RingFrames, u32 PrefillFrames) {
#if defined(MA_NO_DEVICE_IO)
    (void)RingFrames;
    (void)PrefillFrames;
    return core::Fail(
        core::ErrorCode::Unsupported,
        "audio device output is not compiled into PLANA_HEADLESS_ONLY builds"
    );
#else
    if (!Self->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "audio engine is not initialized");
    }
    if (Self->DeviceRunning) {
        return {};
    }
    EnableOutputRing(RingFrames);
    const std::vector<f32> Silence(
        static_cast<usize>(std::min(PrefillFrames, RingFrames)) * Self->Config.Channels,
        0.0f
    );
    (void)Self->Ring.Write(Silence, PrefillFrames);
    ma_device_config DeviceConfig = ma_device_config_init(ma_device_type_playback);
    DeviceConfig.playback.format = ma_format_f32;
    DeviceConfig.playback.channels = Self->Config.Channels;
    DeviceConfig.sampleRate = Self->Config.SampleRate;
    DeviceConfig.dataCallback = DeviceDataCallback;
    DeviceConfig.pUserData = this;
    Self->Device = std::make_unique_for_overwrite<ma_device>();
    ma_result Result = ma_device_init(nullptr, &DeviceConfig, Self->Device.get());
    if (Result != MA_SUCCESS) {
        Self->Device.reset();
        DisableOutputRing();
        return core::Fail(core::ErrorCode::IoFailed, std::format("ma_device_init failed: {}", ResultText(Result)));
    }
    Result = ma_device_start(Self->Device.get());
    if (Result != MA_SUCCESS) {
        ma_device_uninit(Self->Device.get());
        Self->Device.reset();
        DisableOutputRing();
        return core::Fail(core::ErrorCode::IoFailed, std::format("ma_device_start failed: {}", ResultText(Result)));
    }
    Self->DeviceRunning = true;
    return {};
#endif
}

void AudioEngine::StopDevice() {
#if !defined(MA_NO_DEVICE_IO)
    if (Self->DeviceRunning) {
        ma_device_uninit(Self->Device.get());
        Self->Device.reset();
    }
#endif
    Self->DeviceRunning = false;
}

bool AudioEngine::IsDeviceRunning() const noexcept {
    return Self->DeviceRunning;
}

u64 AudioEngine::GetClockFrames() const noexcept {
    return Self->Initialized ? ma_engine_get_time_in_pcm_frames(&Self->Engine) : 0u;
}

core::Json AudioEngine::Inspect() const {
    core::Json Streams = core::Json::MakeArray();
    for (const auto& [Id, Entry] : Self->Streams) {
        const AudioStreamHandle Handle{.Value = Id};
        Streams.PushBack({
            {"handle", Id},
            {"name", Entry->Name},
            {"source",
             Entry->Source == StreamSource::Paudio ? "paudio"
                                                   : (Entry->Source == StreamSource::Decoder ? "decoder" : "pcm")},
            {"playing", IsPlaying(Handle)},
            {"cursor_frames", GetStreamCursorFrames(Handle)},
            {"length_frames", GetStreamLengthFrames(Handle)},
            {"gain", ma_sound_get_volume(&Entry->Sound)},
            {"pan", ma_sound_get_pan(&Entry->Sound)},
            {"low_pass_hz", Entry->LowPassCutoffHz},
            {"through_effects", Entry->ToEffects},
            {"looping", ma_sound_is_looping(&Entry->Sound) == MA_TRUE},
        });
    }
    return core::Json{
        {"subsystem", "plana::audio::AudioEngine"},
        {"initialized", Self->Initialized},
        {"backend", std::format("miniaudio {}", MA_VERSION_STRING)},
        {"codec", opus_get_version_string()},
        {"output", Self->DeviceRunning ? "device" : (Self->RingEnabled ? "ring" : "offline")},
        {"device_open", Self->DeviceRunning},
        {"output_ring",
         {
             {"enabled", Self->RingEnabled},
             {"capacity_frames", Self->RingEnabled ? Self->Ring.GetCapacityFrames() : 0u},
             {"buffered_frames", GetOutputBufferedFrames()},
             {"played_frames", GetOutputPlayedFrames()},
             {"underrun_frames", GetOutputUnderrunFrames()},
             {"overflow_frames", GetOutputOverflowFrames()},
             {"suspended", Self->OutputSuspended},
             {"refill_frames", Self->RefillFrames},
         }},
        {"effects_reverb",
         {
             {"decay_sec", Self->Room != nullptr ? Self->Room->GetDecaySec() : 0.0f},
             {"wet_gain", Self->Room != nullptr ? Self->Room->GetWetGain() : 0.0f},
         }},
        {"sample_rate", Self->Config.SampleRate},
        {"channels", Self->Config.Channels},
        {"clock_frames", GetClockFrames()},
        {"streams", std::move(Streams)},
    };
}

}  // namespace plana::audio
