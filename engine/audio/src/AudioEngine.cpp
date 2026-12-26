#include "plana/audio/AudioEngine.h"

#include <miniaudio.h>
#include <opus.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <format>
#include <map>
#include <memory>
#include <optional>
#include <string_view>
#include <utility>

#include "HeadphoneFilters.h"
#include "OutputRing.h"
#include "PaudioSource.h"
#include "Reverb.h"
#include "SpatialPanner.h"
#include "plana/asset/AssetFormat.h"
#include "plana/core/EngineRates.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"

static_assert(
    MA_VERSION_MAJOR == 0 && MA_VERSION_MINOR == 11 && MA_VERSION_REVISION == 26,
    "miniaudio version changed: re-check the private ma_sound fields AudioEngine.cpp uses"
);

namespace plana::audio {

namespace {

// Returns true when the command failed.
bool LogIfFailed(ma_result Result, std::string_view Command) {
    if (Result == MA_SUCCESS) {
        return false;
    }
    PLANA_LOG_ERROR("cannot {} an audio stream: {}", Command, ma_result_description(Result));
    return true;
}

enum class StreamSource : u8 {
    Decoder,
    Pcm,
    Paudio,
};

struct PannerNode {
    ma_node_base Base{};
    SpatialPanner Panner;
};

void ProcessPanner(ma_node* Node, const float** FramesIn, ma_uint32*, float** FramesOut, ma_uint32* FrameCountOut) {
    static_cast<PannerNode*>(Node)->Panner.Process(FramesIn[0], FramesOut[0], *FrameCountOut);
}

ma_node_vtable PannerVtable{
    .onProcess = ProcessPanner,
    .onGetRequiredInputFrameCount = nullptr,
    .inputBusCount = 1,
    .outputBusCount = 1,
    .flags = 0,
};

// Turns the whole mix down while many sounds together are louder than a speaker can play, instead of cutting the tops
// off the wave. A mix that fits passes unchanged.
class MixLimiter {
public:
    void Apply(std::span<f32> Samples, u32 Channels) {
        const auto TooLoud = [](f32 Sample) {
            return std::abs(Sample) > 1.0f;
        };
        if (Gain == 1.0f && std::ranges::none_of(Samples, TooLoud)) {
            return;
        }
        for (usize Start = 0; Start + Channels <= Samples.size(); Start += Channels) {
            const std::span<f32> Frame = Samples.subspan(Start, Channels);
            f32 FramePeak = 0.0f;
            for (const f32 Sample : Frame) {
                FramePeak = std::max(FramePeak, std::abs(Sample));
            }
            Gain += (1.0f - Gain) * RecoveryPerFrame;
            if (Gain > 1.0f - InaudibleStep) {
                Gain = 1.0f;
            }
            if (FramePeak * Gain > 1.0f) {
                Gain = 1.0f / FramePeak;
            }
            for (f32& Sample : Frame) {
                Sample *= Gain;
            }
        }
    }

private:
    static constexpr f32 RecoverySec = 0.1f;
    static constexpr f32 RecoveryPerFrame = 1.0f / (RecoverySec * static_cast<f32>(core::AudioSampleRateHz));
    static constexpr f32 InaudibleStep = 1.0e-3f;

    f32 Gain = 1.0f;
};

struct StreamState {
    std::string Name;
    SoundCategory Category = SoundCategory::Effects;
    SpatialMix Mix{};
    StreamSource Source = StreamSource::Pcm;
    std::vector<u8> EncodedBytes;
    std::vector<f32> PcmSamples;
    ma_decoder Decoder{};
    ma_audio_buffer Buffer{};
    std::unique_ptr<PaudioSource> Paudio;
    ma_sound Sound{};
    ma_lpf_node LowPass{};
    // Made for the first direction: only two-channel engines place streams.
    std::unique_ptr<PannerNode> Panner;
    f32 LowPassCutoffHz = 0.0f;
    bool SourceReady = false;
    bool SoundReady = false;
    bool LowPassReady = false;
    bool ToEffects = false;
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
        if (Panner != nullptr) {
            ma_node_uninit(Panner.get(), nullptr);
        }
        if (SourceReady) {
            if (Source == StreamSource::Decoder) {
                ma_decoder_uninit(&Decoder);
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

constexpr auto OpenCategoryGains = [] {
    std::array<f32, core::EnumValues<SoundCategory>.size()> Gains{};
    Gains.fill(1.0f);
    return Gains;
}();

struct EffectsNode {
    ma_node_base Base{};
    Reverb* Room = nullptr;
};

void ProcessEffects(ma_node* Node, const float** FramesIn, ma_uint32*, float** FramesOut, ma_uint32* FrameCountOut) {
    auto* const Effects = static_cast<EffectsNode*>(Node);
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
    explicit Impl(AudioEngineConfig InConfig)
        : Config(std::move(InConfig)) {}

    const AudioEngineConfig Config;
    ma_engine Engine{};
    bool Initialized = false;
    u32 NextStreamId = 1;
    std::map<u32, std::unique_ptr<StreamState>> Streams;
    std::array<f32, core::EnumValues<SoundCategory>.size()> CategoryGains = OpenCategoryGains;
    std::vector<f32> DiscardBuffer;
    MixLimiter Limiter;
    std::unique_ptr<Reverb> Room;
    EffectsNode Effects{};
    bool EffectsReady = false;
    std::optional<HeadphoneFilters> Filters;
    bool Headphones = false;

    OutputRing Ring;
    bool RingEnabled = false;
    std::optional<std::vector<f32>> RecordedSamples;
    std::atomic<u64> PlayedFrames{0};
    std::atomic<u64> UnderrunFrames{0};
    u64 OverflowFrames = 0;
    bool OutputSuspended = false;
    u64 RefillFrames = 0;
#if !defined(MA_NO_DEVICE_IO)
    std::unique_ptr<ma_device> Device;
#endif
    bool DeviceRunning = false;

    // The sound goes through the nodes the stream has: low-pass, panner, effects.
    void ConnectNodes(StreamState& Stream) {
        ma_node* Next = Stream.ToEffects ? static_cast<ma_node*>(&Effects) : ma_engine_get_endpoint(&Engine);
        const auto PutBefore = [&Next](ma_node* Node) {
            LogIfFailed(ma_node_attach_output_bus(Node, 0, Next, 0), "connect");
            Next = Node;
        };
        if (Stream.Panner != nullptr) {
            PutBefore(Stream.Panner.get());
        }
        if (Stream.LowPassReady) {
            PutBefore(&Stream.LowPass);
        }
        PutBefore(&Stream.Sound);
    }

    void ApplyGain(StreamState& Stream) const {
        ma_sound_set_volume(&Stream.Sound, Stream.Mix.Gain * CategoryGains[static_cast<usize>(Stream.Category)]);
    }

    [[nodiscard]] const HeadphoneFilters* FiltersInUse() const {
        return Headphones && Filters.has_value() ? &*Filters : nullptr;
    }

    void AddPanner(StreamState& Stream) {
        const std::array<ma_uint32, 1> BusChannels = {Config.Channels};
        ma_node_config NodeConfig = ma_node_config_init();
        NodeConfig.vtable = &PannerVtable;
        NodeConfig.pInputChannels = BusChannels.data();
        NodeConfig.pOutputChannels = BusChannels.data();
        auto NewPanner = std::make_unique<PannerNode>();
        if (LogIfFailed(
                ma_node_init(ma_engine_get_node_graph(&Engine), &NodeConfig, nullptr, NewPanner.get()),
                "place"
            )) {
            return;
        }
        NewPanner->Panner.SetHrtfFilters(FiltersInUse());
        Stream.Panner = std::move(NewPanner);
        ConnectNodes(Stream);
    }

    [[nodiscard]] StreamState* Find(AudioStreamHandle Handle) const {
        const auto Found = Streams.find(Handle.Value);
        return (Found != Streams.end()) ? Found->second.get() : nullptr;
    }

    [[nodiscard]] StreamState* FindForCommand(AudioStreamHandle Handle, std::string_view Command) const {
        StreamState* const Found = Find(Handle);
        if (Found == nullptr) {
            PLANA_LOG_WARN("cannot {} audio stream {}: it is not open", Command, Handle.Value);
        }
        return Found;
    }

    [[nodiscard]] core::Result<AudioStreamHandle> Register(std::unique_ptr<StreamState> NewStream) {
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
        ApplyGain(*NewStream);
        const AudioStreamHandle Handle{.Value = NextStreamId++};
        Streams.emplace(Handle.Value, std::move(NewStream));
        return Handle;
    }
};

AudioEngine::AudioEngine()
    : Self(std::make_unique<Impl>(AudioEngineConfig{})) {}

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
    Self = std::make_unique<Impl>(AudioEngineConfig{.SampleRate = Config.SampleRate, .Channels = Config.Channels});
    ma_engine_config EngineConfig = ma_engine_config_init();
    EngineConfig.noDevice = MA_TRUE;
    EngineConfig.noAutoStart = MA_TRUE;
    EngineConfig.channels = Config.Channels;
    EngineConfig.sampleRate = Config.SampleRate;
    EngineConfig.defaultVolumeSmoothTimeInPCMFrames = MixSmoothingFrames;
    if (!Config.HeadphoneFilters.empty()) {
        core::Result<HeadphoneFilters> Parsed = HeadphoneFilters::Parse(Config.HeadphoneFilters, Config.SampleRate);
        if (!Parsed) {
            return core::Fail(std::move(Parsed).error());
        }
        Self->Filters = *std::move(Parsed);
    }
    const ma_result Result = ma_engine_init(&EngineConfig, &Self->Engine);
    if (Result != MA_SUCCESS) {
        return core::Fail(core::ErrorCode::Internal, std::format("ma_engine_init failed: {}", ResultText(Result)));
    }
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
    ma_node_attach_output_bus(&Self->Effects, 0, ma_engine_get_endpoint(&Self->Engine), 0);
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
    SoundCategory Category,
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
    NewStream->Category = Category;
    if (IsAssetContainer(EncodedBytes)) {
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
    SoundCategory Category,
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
    NewStream->Category = Category;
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
    Self->Streams.erase(Stream.Value);
}

void AudioEngine::Play(AudioStreamHandle Stream, u64 DelayFrames) {
    if (StreamState* const Found = Self->FindForCommand(Stream, "play")) {
        ma_sound_set_start_time_in_pcm_frames(
            &Found->Sound,
            ma_engine_get_time_in_pcm_frames(&Self->Engine) + DelayFrames
        );
        LogIfFailed(ma_sound_start(&Found->Sound), "play");
    }
}

void AudioEngine::Pause(AudioStreamHandle Stream) {
    if (StreamState* const Found = Self->FindForCommand(Stream, "pause")) {
        LogIfFailed(ma_sound_stop(&Found->Sound), "pause");
    }
}

void AudioEngine::SeekToFrame(AudioStreamHandle Stream, u64 Frame) {
    StreamState* const Found = Self->FindForCommand(Stream, "seek");
    if (Found == nullptr || LogIfFailed(ma_sound_seek_to_pcm_frame(&Found->Sound, Frame), "seek")) {
        return;
    }
    Found->Sound.processingCacheFramesRemaining = 0;
    Found->PendingSeek = Frame;
}

bool AudioEngine::IsPlaying(AudioStreamHandle Stream) const {
    const StreamState* const Found = Self->Find(Stream);
    return Found != nullptr && ma_sound_is_playing(&Found->Sound) == MA_TRUE;
}

bool AudioEngine::IsAtEnd(AudioStreamHandle Stream) const {
    const StreamState* const Found = Self->Find(Stream);
    return Found != nullptr && ma_sound_at_end(&Found->Sound) == MA_TRUE;
}

void AudioEngine::SetStreamMix(AudioStreamHandle Stream, const SpatialMix& Mix) {
    StreamState* const Found = Self->FindForCommand(Stream, "set the mix of");
    if (Found == nullptr) {
        return;
    }
    Found->Mix = Mix;
    Self->ApplyGain(*Found);
    if (Found->Panner == nullptr && Mix.Direction != core::Vec3{0.0f} && Self->Config.Channels == 2u) {
        Self->AddPanner(*Found);
    }
    if (Found->Panner != nullptr) {
        Found->Panner->Panner.SetDirection(Mix.Direction);
    }
}

void AudioEngine::SetCategoryGain(SoundCategory Category, f32 Gain) {
    f32& Current = Self->CategoryGains[static_cast<usize>(Category)];
    if (Current == Gain) {
        return;
    }
    Current = Gain;
    for (const auto& [Id, Stream] : Self->Streams) {
        Self->ApplyGain(*Stream);
    }
}

void AudioEngine::SetMasterGain(f32 Gain) {
    if (Self->Initialized) {
        LogIfFailed(ma_engine_set_volume(&Self->Engine, Gain), "set the master volume of");
    }
}

void AudioEngine::SetHeadphones(bool Headphones) {
    if (Headphones == Self->Headphones) {
        return;
    }
    Self->Headphones = Headphones;
    for (const auto& [Id, Stream] : Self->Streams) {
        if (Stream->Panner != nullptr) {
            Stream->Panner->Panner.SetHrtfFilters(Self->FiltersInUse());
        }
    }
}

void AudioEngine::SetStreamLowPass(AudioStreamHandle Stream, f32 CutoffHz) {
    StreamState* const Found = Self->FindForCommand(Stream, "filter");
    if (Found == nullptr || !(CutoffHz > 0.0f)) {
        return;
    }
    const f64 Cutoff = std::min<f64>(CutoffHz, 0.45 * static_cast<f64>(Self->Config.SampleRate));
    ma_lpf_node_config Config = ma_lpf_node_config_init(Self->Config.Channels, Self->Config.SampleRate, Cutoff, 2u);
    if (Found->LowPassReady) {
        if (LogIfFailed(ma_lpf_node_reinit(&Config.lpf, &Found->LowPass), "filter")) {
            return;
        }
    } else {
        ma_node_graph* const Graph = ma_engine_get_node_graph(&Self->Engine);
        if (LogIfFailed(ma_lpf_node_init(Graph, &Config, nullptr, &Found->LowPass), "filter")) {
            return;
        }
        Found->LowPassReady = true;
        Self->ConnectNodes(*Found);
    }
    Found->LowPassCutoffHz = static_cast<f32>(Cutoff);
}

void AudioEngine::SetStreamThroughEffects(AudioStreamHandle Stream) {
    if (StreamState* const Found = Self->FindForCommand(Stream, "add effects to")) {
        Found->ToEffects = true;
        Self->ConnectNodes(*Found);
    }
}

void AudioEngine::SetStreamLooping(AudioStreamHandle Stream, bool Looping) {
    if (StreamState* const Found = Self->FindForCommand(Stream, "loop")) {
        ma_sound_set_looping(&Found->Sound, Looping ? MA_TRUE : MA_FALSE);
    }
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
    ma_uint64 Cursor = 0;
    ma_data_source_get_cursor_in_pcm_frames(Found->GetDataSource(), &Cursor);
    return Cursor - std::min<ma_uint64>(Cursor, Found->Sound.processingCacheFramesRemaining);
}

u64 AudioEngine::GetStreamLengthFrames(AudioStreamHandle Stream) const {
    StreamState* const Found = Self->Find(Stream);
    if (Found == nullptr) {
        return 0;
    }
    ma_uint64 Length = 0;
    ma_data_source_get_length_in_pcm_frames(Found->GetDataSource(), &Length);
    return Length;
}

usize AudioEngine::GetStreamCount() const noexcept {
    return Self->Streams.size();
}

u64 AudioEngine::MixFrames(u32 FrameCount, std::span<f32> Out) {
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
    ma_engine_read_pcm_frames(&Self->Engine, Target, FrameCount, &FramesRead);
    if (FramesRead < FrameCount) {
        std::fill(Target + (FramesRead * Self->Config.Channels), Target + Samples, 0.0f);
        ma_engine_set_time_in_pcm_frames(
            &Self->Engine,
            ma_engine_get_time_in_pcm_frames(&Self->Engine) + (FrameCount - FramesRead)
        );
    }
    Self->Limiter.Apply(std::span<f32>(Target, Samples), Self->Config.Channels);
    for (auto& [Id, Entry] : Self->Streams) {
        if (Entry->Sound.seekTarget == ~ma_uint64{0}) {
            Entry->PendingSeek.reset();
        }
    }
    if (Self->RecordedSamples.has_value()) {
        Self->RecordedSamples->insert(Self->RecordedSamples->end(), Target, Target + Samples);
    }
    if (Self->RingEnabled && !Self->OutputSuspended) {
        const u64 Queued = Self->Ring.Write(std::span<const f32>(Target, Samples), FrameCount);
        Self->OverflowFrames += FrameCount - Queued;
    }
    return FrameCount;
}

void AudioEngine::StartSampleRecording() {
    Self->RecordedSamples.emplace();
}

std::vector<f32> AudioEngine::TakeRecordedSamples() {
    return std::exchange(Self->RecordedSamples, std::nullopt).value_or(std::vector<f32>{});
}

void AudioEngine::EnableOutputRing(u32 CapacityFrames) {
    if (Self->DeviceRunning) {
        return;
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

void DeviceDataCallback(ma_device* Device, void* Output, const void*, ma_uint32 FrameCount) {
    auto* const Engine = static_cast<AudioEngine*>(Device->pUserData);
    const usize Samples = static_cast<usize>(FrameCount) * Device->playback.channels;
    Engine->PullOutputFrames(FrameCount, std::span<f32>(static_cast<f32*>(Output), Samples));
}

}  // namespace
#endif

core::Result<void> AudioEngine::StartDevice([[maybe_unused]] u32 RingFrames, [[maybe_unused]] u32 PrefillFrames) {
#if defined(MA_NO_DEVICE_IO)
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
    Self->Ring.Write(Silence, PrefillFrames);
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
            {"category", core::EnumName(Entry->Category)},
            {"source",
             Entry->Source == StreamSource::Paudio ? "paudio"
                                                   : (Entry->Source == StreamSource::Decoder ? "decoder" : "pcm")},
            {"playing", IsPlaying(Handle)},
            {"cursor_frames", GetStreamCursorFrames(Handle)},
            {"length_frames", GetStreamLengthFrames(Handle)},
            {"gain", ma_sound_get_volume(&Entry->Sound)},
            {"pan", Entry->Mix.Direction.x},
            {"low_pass_hz", Entry->LowPassCutoffHz},
            {"through_effects", Entry->ToEffects},
            {"looping", ma_sound_is_looping(&Entry->Sound) == MA_TRUE},
        });
    }
    return core::Json{
        {"subsystem", "plana::audio::AudioEngine"},
        {"initialized", Self->Initialized},
        {"headphones", Self->FiltersInUse() != nullptr},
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
