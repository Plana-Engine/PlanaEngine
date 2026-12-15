#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/render/GoldenImage.h"

TEST_CASE("GoldenImage PNG round-trip and SSIM/RMSE threshold comparison", "[render][golden]") {
    plana::render::ImageRgba8 BaseImage{};
    BaseImage.Width = 64;
    BaseImage.Height = 64;
    BaseImage.Pixels.resize(64ULL * 64ULL * 4ULL, 255);

    for (plana::u32 Py = 0; Py < BaseImage.Height; ++Py) {
        for (plana::u32 Px = 0; Px < BaseImage.Width; ++Px) {
            const plana::usize Off = (static_cast<plana::usize>(Py) * BaseImage.Width + Px) * 4ULL;
            BaseImage.Pixels[Off + 0] = static_cast<plana::u8>(Px * 4u);
            BaseImage.Pixels[Off + 1] = static_cast<plana::u8>(Py * 4u);
            BaseImage.Pixels[Off + 2] = 128u;
            BaseImage.Pixels[Off + 3] = 255u;
        }
    }

    const auto IdentityDiff = plana::render::CompareGoldenImage(BaseImage, BaseImage);
    REQUIRE(IdentityDiff.Passed);
    REQUIRE(IdentityDiff.Rmse == Catch::Approx(0.0).margin(1e-9));
    REQUIRE(IdentityDiff.Ssim == Catch::Approx(1.0).margin(1e-9));

    plana::render::ImageRgba8 SlightlyJittered = BaseImage;
    for (plana::usize Index = 0; Index < SlightlyJittered.Pixels.size(); Index += 16) {
        if (SlightlyJittered.Pixels[Index] < 254) {
            SlightlyJittered.Pixels[Index] += 1;
        }
    }
    const auto MinorDiff = plana::render::CompareGoldenImage(SlightlyJittered, BaseImage);
    REQUIRE(MinorDiff.Passed);
    REQUIRE(MinorDiff.Ssim > 0.99);

    plana::render::ImageRgba8 Corrupted = BaseImage;
    for (plana::u32 Py = 16; Py < 48; ++Py) {
        for (plana::u32 Px = 16; Px < 48; ++Px) {
            const plana::usize Off = (static_cast<plana::usize>(Py) * Corrupted.Width + Px) * 4ULL;
            Corrupted.Pixels[Off + 0] = 255u;
            Corrupted.Pixels[Off + 1] = 0u;
            Corrupted.Pixels[Off + 2] = 255u;
        }
    }
    plana::render::ImageRgba8 Heatmap{};
    const auto MajorDiff = plana::render::CompareGoldenImage(Corrupted, BaseImage, {}, &Heatmap);
    REQUIRE_FALSE(MajorDiff.Passed);
    REQUIRE(Heatmap.IsValid());

    const std::filesystem::path TemporaryPng =
        plana::test::MakeUniqueTemporaryPath("plana_golden_roundtrip_test", ".png");
    REQUIRE(plana::render::SavePng(TemporaryPng, BaseImage));

    const plana::core::Result<plana::render::ImageRgba8> RoundTrip = plana::render::LoadPng(TemporaryPng);
    REQUIRE(RoundTrip);
    const plana::render::ImageRgba8& Loaded = *RoundTrip;
    const auto RoundTripDiff = plana::render::CompareGoldenImage(Loaded, BaseImage);
    REQUIRE(RoundTripDiff.MaxChannelDelta == 0);
    std::error_code Ec;
    std::filesystem::remove(TemporaryPng, Ec);
}

namespace {

// A PNG signature followed by one chunk (no CRC check: the metadata reader does not need it).
void WritePngWithChunk(
    const std::filesystem::path& Path,
    std::string_view Type,
    std::string_view Data,
    plana::u32 Length
) {
    std::ofstream Out(Path, std::ios::binary | std::ios::trunc);
    Out << "\x89PNG\r\n\x1a\n";
    Out.put(static_cast<char>((Length >> 24u) & 0xFFu));
    Out.put(static_cast<char>((Length >> 16u) & 0xFFu));
    Out.put(static_cast<char>((Length >> 8u) & 0xFFu));
    Out.put(static_cast<char>(Length & 0xFFu));
    Out << Type << Data << std::string(4, '\0');
}

}  // namespace

TEST_CASE("PNG files say why they could not be written or read", "[render][golden]") {
    const plana::test::ScopedTemporaryDirectory Directory("plana_png_errors");
    const plana::render::ImageRgba8 Broken{.Width = 2, .Height = 2, .Pixels = {1, 2, 3}};

    const plana::core::Result<std::vector<plana::u8>> Encoded = plana::render::EncodePng(Broken, {});
    REQUIRE_FALSE(Encoded);
    CHECK(Encoded.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK_FALSE(plana::render::SavePng({}, Broken));
    const plana::core::Result<void> Saved = plana::render::SavePng(Directory.Path / "broken.png", Broken);
    REQUIRE_FALSE(Saved);
    CHECK(Saved.error().Message.find("broken.png") != std::string::npos);

    const plana::core::Result<plana::render::ImageRgba8> Missing =
        plana::render::LoadPng(Directory.Path / "absent.png");
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == plana::core::ErrorCode::NotFound);
    CHECK_FALSE(plana::render::LoadPng({}));
    const plana::core::Result<std::string> NoFile =
        plana::render::ReadPngCaptureMetadata(Directory.Path / "absent.png");
    REQUIRE_FALSE(NoFile);
    CHECK(NoFile.error().Code == plana::core::ErrorCode::IoFailed);

    const std::filesystem::path Crafted = Directory.Path / "crafted.png";
    const auto MetadataError = [&Crafted]() {
        return plana::render::ReadPngCaptureMetadata(Crafted).error();
    };
    WritePngWithChunk(Crafted, "tEXt", "", 0xFFFFu);
    CHECK(MetadataError().Message.find("runs past the end") != std::string::npos);
    const std::string Compressed = std::string("plana_capture") + '\0' + '\1' + '\0' + "x";
    WritePngWithChunk(Crafted, "iTXt", Compressed, static_cast<plana::u32>(Compressed.size()));
    CHECK(MetadataError().Message.find("compressed") != std::string::npos);
    const std::string CutOff = std::string("plana_capture") + '\0' + '\0' + '\0' + "language";
    WritePngWithChunk(Crafted, "iTXt", CutOff, static_cast<plana::u32>(CutOff.size()));
    CHECK(MetadataError().Message.find("cut off") != std::string::npos);
    CHECK(MetadataError().Code == plana::core::ErrorCode::InvalidData);
}
