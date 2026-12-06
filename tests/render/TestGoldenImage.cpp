#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <system_error>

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

    // Minor 1-LSB perturbation passes default hardware <-> Lavapipe tolerances
    plana::render::ImageRgba8 SlightlyJittered = BaseImage;
    for (plana::usize Index = 0; Index < SlightlyJittered.Pixels.size(); Index += 16) {
        if (SlightlyJittered.Pixels[Index] < 254) {
            SlightlyJittered.Pixels[Index] += 1;
        }
    }
    const auto MinorDiff = plana::render::CompareGoldenImage(SlightlyJittered, BaseImage);
    REQUIRE(MinorDiff.Passed);
    REQUIRE(MinorDiff.Ssim > 0.99);

    // Major visual corruption fails Golden Image check and populates heatmap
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

    plana::render::ImageRgba8 Loaded{};
    REQUIRE(plana::render::LoadPng(TemporaryPng, Loaded));
    const auto RoundTripDiff = plana::render::CompareGoldenImage(Loaded, BaseImage);
    REQUIRE(RoundTripDiff.MaxChannelDelta == 0);
    std::error_code Ec;
    std::filesystem::remove(TemporaryPng, Ec);
}
