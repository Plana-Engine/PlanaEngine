#include "PaudioSource.h"

#include <opus.h>

#include <algorithm>
#include <format>
#include <optional>

#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"
#include "plana/core/EngineRates.h"

namespace plana::audio {

namespace {

[[nodiscard]] PaudioSource& AsSource(ma_data_source* DataSource) noexcept {
    return *static_cast<PaudioSource*>(DataSource);
}

// Repositions to output frame Frame: reset the decoder and restart PreRollFrames before the packet that holds it.
void SeekSource(PaudioSource& Source, u64 Frame) noexcept {
    Source.Cursor = std::min(Frame, Source.TotalFrames);
    const u64 EncodedTarget = Source.Cursor + Source.PreSkip;
    const u64 EncodedStart = (EncodedTarget > Source.PreRollFrames) ? (EncodedTarget - Source.PreRollFrames) : 0u;
    Source.NextPacket = static_cast<u32>(EncodedStart / Source.FramesPerPacket);
    Source.NextPacketOutputFrame =
        (static_cast<i64>(Source.NextPacket) * Source.FramesPerPacket) - static_cast<i64>(Source.PreSkip);
    Source.PendingOffset = 0;
    Source.PendingCount = 0;
    (void)opus_decoder_ctl(Source.Decoder, OPUS_RESET_STATE);
}

// Decodes the next packet into Pending. Returns false past the last packet.
[[nodiscard]] bool DecodeNextPacket(PaudioSource& Source) noexcept {
    if (Source.NextPacket >= Source.PacketOffsets.size()) {
        return false;
    }
    const u8* const Packet = Source.ContainerBytes.data() + Source.PacketOffsets[Source.NextPacket];
    const i32 Decoded = opus_decode_float(
        Source.Decoder,
        Packet,
        static_cast<opus_int32>(Source.PacketSizes[Source.NextPacket]),
        Source.Pending.data(),
        static_cast<i32>(Source.FramesPerPacket),
        0
    );
    const i64 PacketStart = Source.NextPacketOutputFrame;
    ++Source.NextPacket;
    Source.NextPacketOutputFrame += Source.FramesPerPacket;
    const u32 Frames = (Decoded > 0) ? static_cast<u32>(Decoded) : 0u;
    if (Decoded < 0) {
        // A corrupt packet plays as silence instead of stopping the stream.
        std::ranges::fill(Source.Pending, 0.0f);
    }
    const u32 Valid = (Decoded < 0) ? Source.FramesPerPacket : Frames;
    // Drop the frames before the cursor (pre-skip and pre-roll).
    const i64 Skip = std::clamp<i64>(static_cast<i64>(Source.Cursor) - PacketStart, 0, Valid);
    Source.PendingOffset = static_cast<u32>(Skip);
    Source.PendingCount = Valid - static_cast<u32>(Skip);
    return true;
}

ma_result ReadSource(ma_data_source* DataSource, void* FramesOut, ma_uint64 FrameCount, ma_uint64* FramesRead) {
    PaudioSource& Source = AsSource(DataSource);
    auto* Out = static_cast<f32*>(FramesOut);
    u64 Done = 0;
    const u64 Wanted = std::min<u64>(FrameCount, Source.TotalFrames - std::min(Source.Cursor, Source.TotalFrames));
    while (Done < Wanted) {
        if (Source.PendingCount == 0u) {
            if (!DecodeNextPacket(Source)) {
                break;
            }
            continue;
        }
        const u64 Take = std::min<u64>(Source.PendingCount, Wanted - Done);
        // miniaudio may read with no output buffer to discard frames.
        if (Out != nullptr) {
            std::copy_n(
                Source.Pending.begin() +
                    static_cast<std::ptrdiff_t>(static_cast<usize>(Source.PendingOffset) * Source.Channels),
                static_cast<usize>(Take) * Source.Channels,
                Out + (Done * Source.Channels)
            );
        }
        Source.PendingOffset += static_cast<u32>(Take);
        Source.PendingCount -= static_cast<u32>(Take);
        Source.Cursor += Take;
        Done += Take;
    }
    if (FramesRead != nullptr) {
        *FramesRead = Done;
    }
    return (Done == 0u && FrameCount > 0u) ? MA_AT_END : MA_SUCCESS;
}

ma_result SeekSourceCallback(ma_data_source* DataSource, ma_uint64 Frame) {
    SeekSource(AsSource(DataSource), Frame);
    return MA_SUCCESS;
}

ma_result GetFormat(
    ma_data_source* DataSource,
    ma_format* Format,
    ma_uint32* Channels,
    ma_uint32* SampleRate,
    ma_channel* ChannelMap,
    size_t ChannelMapCap
) {
    const PaudioSource& Source = AsSource(DataSource);
    *Format = ma_format_f32;
    *Channels = Source.Channels;
    *SampleRate = core::AudioSampleRateHz;
    ma_channel_map_init_standard(ma_standard_channel_map_default, ChannelMap, ChannelMapCap, Source.Channels);
    return MA_SUCCESS;
}

ma_result GetCursor(ma_data_source* DataSource, ma_uint64* Cursor) {
    *Cursor = AsSource(DataSource).Cursor;
    return MA_SUCCESS;
}

ma_result GetLength(ma_data_source* DataSource, ma_uint64* Length) {
    *Length = AsSource(DataSource).TotalFrames;
    return MA_SUCCESS;
}

constexpr ma_data_source_vtable PaudioVtable = {
    .onRead = ReadSource,
    .onSeek = SeekSourceCallback,
    .onGetDataFormat = GetFormat,
    .onGetCursor = GetCursor,
    .onGetLength = GetLength,
    .onSetLooping = nullptr,
    .flags = 0,
};

}  // namespace

bool IsAssetContainer(std::span<const u8> Bytes) noexcept {
    return core::ReadPod<u32>(Bytes) == asset::AssetContainerMagic;
}

PaudioSource::~PaudioSource() {
    if (Decoder != nullptr) {
        ma_data_source_uninit(&Base);
        opus_decoder_destroy(Decoder);
    }
}

core::Result<void> InitializePaudioSource(std::vector<u8> ContainerBytes, PaudioSource& OutSource) {
    const core::Result<asset::AssetContainerDirectory> Directory = asset::ParseAssetContainerDirectory(ContainerBytes);
    if (!Directory) {
        return core::Fail(Directory.error().WithContext("not a .paudio container"));
    }
    if (Directory->Header.Kind != asset::AssetKind::Audio) {
        return core::Fail(core::ErrorCode::InvalidData, "not a .paudio container");
    }
    const std::vector<asset::AssetChunkEntry>& Chunks = Directory->Chunks;
    const asset::AssetChunkEntry* const HeaderChunk = asset::FindChunkEntry(Chunks, asset::ChunkAudioHeader);
    const asset::AssetChunkEntry* const PacketChunk = asset::FindChunkEntry(Chunks, asset::ChunkAudioPackets);
    const std::optional<asset::AudioHeaderBinaryDescription> ReadHeader = HeaderChunk == nullptr
        ? std::nullopt
        : core::ReadPod<asset::AudioHeaderBinaryDescription>(ContainerBytes, HeaderChunk->OffsetBytes);
    if (!ReadHeader || PacketChunk == nullptr || HeaderChunk->SizeBytes < sizeof(asset::AudioHeaderBinaryDescription) ||
        PacketChunk->OffsetBytes > ContainerBytes.size() ||
        PacketChunk->SizeBytes > ContainerBytes.size() - PacketChunk->OffsetBytes) {
        return core::Fail(core::ErrorCode::InvalidData, ".paudio container is missing its header or packets");
    }
    const asset::AudioHeaderBinaryDescription& AudioHeader = *ReadHeader;
    if (AudioHeader.EncodingKind != static_cast<u8>(asset::AudioEncodingKind::RawOpus) ||
        AudioHeader.SampleRateHz != core::AudioSampleRateHz ||
        (AudioHeader.ChannelCount != 1u && AudioHeader.ChannelCount != 2u) || PacketChunk->Param0 == 0u ||
        PacketChunk->Param0 > 5760u) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(
                "unsupported .paudio stream (encoding {}, {} Hz, {} channels, {} frames per packet)",
                AudioHeader.EncodingKind,
                AudioHeader.SampleRateHz,
                AudioHeader.ChannelCount,
                PacketChunk->Param0
            )
        );
    }
    // Every packet takes at least its u16 length: a larger count is a corrupt file, checked before any allocation.
    if (static_cast<u64>(PacketChunk->Param1) * sizeof(u16) > PacketChunk->SizeBytes) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(".paudio claims {} packets in {} bytes", PacketChunk->Param1, PacketChunk->SizeBytes)
        );
    }

    OutSource.ContainerBytes = std::move(ContainerBytes);
    const std::span<const u8> Bytes = OutSource.ContainerBytes;
    OutSource.PacketOffsets.clear();
    OutSource.PacketSizes.clear();
    OutSource.PacketOffsets.reserve(PacketChunk->Param1);
    OutSource.PacketSizes.reserve(PacketChunk->Param1);
    u64 Offset = PacketChunk->OffsetBytes;
    const u64 End = PacketChunk->OffsetBytes + PacketChunk->SizeBytes;
    for (u32 Packet = 0; Packet < PacketChunk->Param1; ++Packet) {
        const std::optional<u16> ReadLength = core::ReadPod<u16>(Bytes, Offset);
        const u16 Length = ReadLength.value_or(u16{0});
        if (!ReadLength || Offset + sizeof(u16) + Length > End) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format(".paudio packet {} runs past the packet chunk", Packet)
            );
        }
        OutSource.PacketOffsets.push_back(Offset + sizeof(u16));
        OutSource.PacketSizes.push_back(Length);
        Offset += sizeof(u16) + Length;
    }

    OutSource.Channels = AudioHeader.ChannelCount;
    OutSource.FramesPerPacket = PacketChunk->Param0;
    OutSource.PreSkip = AudioHeader.PreSkipSamples;
    OutSource.PreRollFrames = AudioHeader.PreRollMs * (core::AudioSampleRateHz / 1000u);
    OutSource.TotalFrames = AudioHeader.TotalFrames;
    OutSource.Pending.assign(static_cast<usize>(OutSource.FramesPerPacket) * OutSource.Channels, 0.0f);

    i32 OpusError = OPUS_OK;
    OutSource.Decoder = opus_decoder_create(
        static_cast<opus_int32>(core::AudioSampleRateHz),
        static_cast<i32>(OutSource.Channels),
        &OpusError
    );
    if (OutSource.Decoder == nullptr || OpusError != OPUS_OK) {
        OutSource.Decoder = nullptr;
        return core::Fail(
            core::ErrorCode::Internal,
            std::format("opus_decoder_create failed: {}", opus_strerror(OpusError))
        );
    }
    ma_data_source_config Config = ma_data_source_config_init();
    Config.vtable = &PaudioVtable;
    if (ma_data_source_init(&Config, &OutSource.Base) != MA_SUCCESS) {
        opus_decoder_destroy(OutSource.Decoder);
        OutSource.Decoder = nullptr;
        return core::Fail(core::ErrorCode::Internal, "ma_data_source_init failed");
    }
    SeekSource(OutSource, 0u);
    return {};
}

}  // namespace plana::audio
