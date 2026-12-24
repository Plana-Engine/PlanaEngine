#include "plana/render/GoldenImage.h"

#include <lodepng.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <span>
#include <string>

#include "plana/core/ByteIo.h"
#include "plana/core/Json.h"

namespace plana::render {

namespace {

f64 ComputeLuma(const u8* Rgba) noexcept {
    const f64 R = static_cast<f64>(Rgba[0]) / 255.0;
    const f64 G = static_cast<f64>(Rgba[1]) / 255.0;
    const f64 B = static_cast<f64>(Rgba[2]) / 255.0;
    return 0.2126 * R + 0.7152 * G + 0.0722 * B;
}

f64 ComputeMeanSsim(const ImageRgba8& ImageA, const ImageRgba8& ImageB) noexcept {
    constexpr u32 WindowSize = 8;
    constexpr f64 C1 = (0.01 * 1.0) * (0.01 * 1.0);
    constexpr f64 C2 = (0.03 * 1.0) * (0.03 * 1.0);

    const u32 Width = ImageA.Width;
    const u32 Height = ImageA.Height;
    if (Width == 0 || Height == 0) {
        return 0.0;
    }

    f64 SsimAccumulated = 0.0;
    u64 BlockCount = 0;

    for (u32 BaseY = 0; BaseY < Height; BaseY += WindowSize) {
        const u32 EndY = std::min(BaseY + WindowSize, Height);
        for (u32 BaseX = 0; BaseX < Width; BaseX += WindowSize) {
            const u32 EndX = std::min(BaseX + WindowSize, Width);
            const u32 Count = (EndX - BaseX) * (EndY - BaseY);
            if (Count == 0) {
                continue;
            }

            f64 SumA = 0.0;
            f64 SumB = 0.0;
            for (u32 Py = BaseY; Py < EndY; ++Py) {
                for (u32 Px = BaseX; Px < EndX; ++Px) {
                    const usize Offset = (static_cast<usize>(Py) * Width + static_cast<usize>(Px)) * 4ULL;
                    SumA += ComputeLuma(&ImageA.Pixels[Offset]);
                    SumB += ComputeLuma(&ImageB.Pixels[Offset]);
                }
            }

            const f64 MeanA = SumA / static_cast<f64>(Count);
            const f64 MeanB = SumB / static_cast<f64>(Count);

            f64 VarA = 0.0;
            f64 VarB = 0.0;
            f64 Covar = 0.0;
            for (u32 Py = BaseY; Py < EndY; ++Py) {
                for (u32 Px = BaseX; Px < EndX; ++Px) {
                    const usize Offset = (static_cast<usize>(Py) * Width + static_cast<usize>(Px)) * 4ULL;
                    const f64 DiffA = ComputeLuma(&ImageA.Pixels[Offset]) - MeanA;
                    const f64 DiffB = ComputeLuma(&ImageB.Pixels[Offset]) - MeanB;
                    VarA += DiffA * DiffA;
                    VarB += DiffB * DiffB;
                    Covar += DiffA * DiffB;
                }
            }

            const f64 InverseN = 1.0 / static_cast<f64>(Count);
            VarA *= InverseN;
            VarB *= InverseN;
            Covar *= InverseN;

            const f64 Numerator = (2.0 * MeanA * MeanB + C1) * (2.0 * Covar + C2);
            const f64 Denominator = (MeanA * MeanA + MeanB * MeanB + C1) * (VarA + VarB + C2);
            SsimAccumulated += (Denominator > 0.0) ? (Numerator / Denominator) : 1.0;
            ++BlockCount;
        }
    }

    return BlockCount > 0 ? (SsimAccumulated / static_cast<f64>(BlockCount)) : 0.0;
}

}  // namespace

core::Json ImageDiffResult::ToJson() const {
    return core::Json{
        {"passed", Passed},
        {"dimensions_match", DimensionsMatch},
        {"rmse", Rmse},
        {"psnr_db", PsnrDb},
        {"ssim", Ssim},
        {"max_channel_delta", MaxChannelDelta},
        {"differing_pixel_ratio", DifferingPixelRatio},
    };
}

core::Result<std::vector<u8>> EncodePng(const ImageRgba8& Image, std::string_view CaptureMetadataText) {
    if (!Image.IsValid()) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("PNG: image {}x{} with {} bytes is not RGBA8", Image.Width, Image.Height, Image.Pixels.size())
        );
    }
    lodepng::State State;
    State.encoder.text_compression = 0;
    if (!CaptureMetadataText.empty()) {
        const std::string Key{CaptureMetadataPngKey};
        const std::string Text{CaptureMetadataText};
        if (const u32 Error = lodepng_add_itext(&State.info_png, Key.c_str(), "", "", Text.c_str()); Error != 0) {
            return core::Fail(
                core::ErrorCode::Internal,
                std::format("PNG capture metadata could not be added: {}", lodepng_error_text(Error))
            );
        }
    }
    std::vector<u8> Png;
    if (const u32 Error = lodepng::encode(Png, Image.Pixels, Image.Width, Image.Height, State); Error != 0) {
        return core::Fail(core::ErrorCode::Internal, std::format("PNG encoding failed: {}", lodepng_error_text(Error)));
    }
    return Png;
}

core::Result<void> SavePng(
    const std::filesystem::path& FilePath,
    const ImageRgba8& Image,
    std::string_view CaptureMetadataText
) {
    if (FilePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "PNG: no file path");
    }

    std::error_code Ec;
    const std::filesystem::path Parent = FilePath.parent_path();
    if (!Parent.empty()) {
        std::filesystem::create_directories(Parent, Ec);
    }

    const core::Result<std::vector<u8>> Png = EncodePng(Image, CaptureMetadataText);
    if (!Png) {
        return core::Fail(Png.error().WithContext(std::format("'{}'", FilePath.string())));
    }
    if (const u32 Error = lodepng::save_file(*Png, FilePath.string()); Error != 0) {
        return core::Fail(
            core::ErrorCode::IoFailed,
            std::format("'{}': PNG could not be saved: {}", FilePath.string(), lodepng_error_text(Error))
        );
    }
    return {};
}

namespace {

struct PngChunk {
    std::string_view Type;
    std::string_view Data;
    usize End = 0;
};

core::Result<PngChunk> ReadPngChunk(std::span<const u8> Bytes, usize Offset) {
    constexpr usize HeadBytes = 8;
    constexpr usize ChecksumBytes = 4;
    if (Bytes.size() < Offset + HeadBytes + ChecksumBytes) {
        return core::Fail(core::ErrorCode::InvalidData, "the file ends before the IEND chunk");
    }
    const usize Length = core::ReadBigEndianU32(Bytes, Offset).value_or(0u);
    const std::string_view Type = core::AsText(Bytes.subspan(Offset + 4, 4));
    if (Length > Bytes.size() - Offset - HeadBytes - ChecksumBytes) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("chunk '{}' runs past the end of the file", Type));
    }
    return PngChunk{
        .Type = Type,
        .Data = core::AsText(Bytes.subspan(Offset + HeadBytes, Length)),
        .End = Offset + HeadBytes + Length + ChecksumBytes,
    };
}

// Both chunk types start with "key\0". An iTXt chunk then has a compression flag and method, a language and a
// translated key, the last two each ended by a zero.
core::Result<std::string> ReadPngText(const PngChunk& Chunk, usize KeyBytes) {
    std::string_view Rest = Chunk.Data.substr(KeyBytes + 1);
    if (Chunk.Type == "tEXt") {
        return std::string(Rest);
    }
    if (Rest.size() < 2 || Rest[0] != 0) {
        return core::Fail(core::ErrorCode::InvalidData, "the capture metadata is compressed");
    }
    const usize LanguageEnd = Rest.find('\0', 2);
    const usize TranslatedKeyEnd =
        LanguageEnd == std::string_view::npos ? LanguageEnd : Rest.find('\0', LanguageEnd + 1);
    if (TranslatedKeyEnd == std::string_view::npos) {
        return core::Fail(core::ErrorCode::InvalidData, "the capture metadata text chunk is cut off");
    }
    return std::string(Rest.substr(TranslatedKeyEnd + 1));
}

core::Result<std::string> FindCaptureMetadata(std::span<const u8> Bytes) {
    constexpr std::array<u8, 8> Signature{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    if (Bytes.size() < Signature.size() || !std::ranges::equal(Signature, Bytes.first(Signature.size()))) {
        return core::Fail(core::ErrorCode::InvalidData, "not a PNG file");
    }
    for (usize Offset = Signature.size(); Offset < Bytes.size();) {
        const core::Result<PngChunk> Chunk = ReadPngChunk(Bytes, Offset);
        if (!Chunk) {
            return core::Fail(Chunk.error());
        }
        if (Chunk->Type == "IEND") {
            break;
        }
        const usize KeyBytes = Chunk->Data.find('\0');
        const bool IsText = Chunk->Type == "iTXt" || Chunk->Type == "tEXt";
        if (IsText && KeyBytes != std::string_view::npos && Chunk->Data.substr(0, KeyBytes) == CaptureMetadataPngKey) {
            return ReadPngText(*Chunk, KeyBytes);
        }
        Offset = Chunk->End;
    }
    return core::Fail(core::ErrorCode::NotFound, "no capture metadata");
}

}  // namespace

core::Result<std::string> ReadPngCaptureMetadata(const std::filesystem::path& FilePath) {
    std::vector<u8> Bytes;
    if (FilePath.empty() || lodepng::load_file(Bytes, FilePath.string()) != 0) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("'{}' could not be read", FilePath.string()));
    }
    core::Result<std::string> Metadata = FindCaptureMetadata(Bytes);
    if (!Metadata) {
        return core::Fail(std::move(Metadata).error().WithContext(std::format("'{}'", FilePath.string())));
    }
    return Metadata;
}

core::Result<ImageRgba8> LoadPng(const std::filesystem::path& FilePath) {
    if (FilePath.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "PNG: no file path");
    }

    ImageRgba8 Image;
    if (const u32 Error = lodepng::decode(Image.Pixels, Image.Width, Image.Height, FilePath.string()); Error != 0) {
        return core::Fail(
            Error == 78 ? core::ErrorCode::NotFound : core::ErrorCode::InvalidData,
            std::format("'{}': PNG could not be loaded: {}", FilePath.string(), lodepng_error_text(Error))
        );
    }
    if (!Image.IsValid()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("'{}': PNG has no pixels", FilePath.string()));
    }
    return Image;
}

ImageDiffResult CompareGoldenImage(
    const ImageRgba8& Actual,
    const ImageRgba8& Expected,
    const GoldenDiffThresholds& Thresholds,
    ImageRgba8* OutDiffHeatmap
) {
    ImageDiffResult Result{};
    if (!Actual.IsValid() || !Expected.IsValid()) {
        return Result;
    }

    if (Actual.Width != Expected.Width || Actual.Height != Expected.Height) {
        Result.DimensionsMatch = false;
        return Result;
    }

    Result.DimensionsMatch = true;
    const usize PixelCount = static_cast<usize>(Actual.Width) * static_cast<usize>(Actual.Height);

    if (OutDiffHeatmap != nullptr) {
        OutDiffHeatmap->Width = Actual.Width;
        OutDiffHeatmap->Height = Actual.Height;
        OutDiffHeatmap->Pixels.resize(PixelCount * 4ULL, 255);
    }

    f64 SumSquaredError = 0.0;
    u8 MaxDelta = 0;
    usize DifferingPixels = 0;

    for (usize PxIndex = 0; PxIndex < PixelCount; ++PxIndex) {
        const usize Base = PxIndex * 4ULL;
        u8 PixelMaxDelta = 0;
        for (usize Channel = 0; Channel < 4ULL; ++Channel) {
            const i32 Diff =
                static_cast<i32>(Actual.Pixels[Base + Channel]) - static_cast<i32>(Expected.Pixels[Base + Channel]);
            const auto AbsoluteDiff = static_cast<u8>(std::abs(Diff));
            PixelMaxDelta = std::max(PixelMaxDelta, AbsoluteDiff);
            MaxDelta = std::max(MaxDelta, AbsoluteDiff);

            const f64 NormalizedDiff = static_cast<f64>(Diff) / 255.0;
            SumSquaredError += NormalizedDiff * NormalizedDiff;
        }

        if (PixelMaxDelta > 0) {
            ++DifferingPixels;
        }

        if (OutDiffHeatmap != nullptr) {
            const u8 Amplified = static_cast<u8>(std::min<u32>(255u, PixelMaxDelta * 4u));
            OutDiffHeatmap->Pixels[Base + 0] = Amplified;
            OutDiffHeatmap->Pixels[Base + 1] = static_cast<u8>(Actual.Pixels[Base + 1] / 4u);
            OutDiffHeatmap->Pixels[Base + 2] = static_cast<u8>(255u - Amplified > 0 ? (255u - Amplified) / 4u : 0u);
            OutDiffHeatmap->Pixels[Base + 3] = 255u;
        }
    }

    const f64 Mse = SumSquaredError / static_cast<f64>(PixelCount * 4ULL);
    Result.Rmse = std::sqrt(Mse);
    Result.PsnrDb = (Mse > 1e-12) ? (-10.0 * std::log10(Mse)) : 99.0;
    Result.Ssim = ComputeMeanSsim(Actual, Expected);
    Result.MaxChannelDelta = MaxDelta;
    Result.DifferingPixelRatio = static_cast<f64>(DifferingPixels) / static_cast<f64>(PixelCount);

    Result.Passed = (Result.Rmse <= Thresholds.MaxRmse) && (Result.Ssim >= Thresholds.MinSsim);
    return Result;
}

}  // namespace plana::render
