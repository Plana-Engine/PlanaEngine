#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

#if defined(PLANA_HAS_COOKER)
#include "plana/asset/AssetTypes.h"
#include "plana/cooker/AudioCooker.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/cooker/VmdCooker.h"
#endif

// Cooker failures come back as core::Result errors: the kind of failure, and a message naming the input.

#if defined(PLANA_HAS_COOKER)
namespace {

using namespace plana;

template <typename ValueType>
void CheckFails(const core::Result<ValueType>& Result, core::ErrorCode Code, std::string_view MessagePart) {
    REQUIRE_FALSE(Result);
    CHECK(Result.error().Code == Code);
    INFO(Result.error().Message);
    CHECK(Result.error().Message.find(MessagePart) != std::string::npos);
}

core::Result<cooker::CookerCliOptions> Parse(std::vector<std::string_view> Args) {
    return cooker::ParseCookerArgs(Args);
}

void WriteFile(const std::filesystem::path& Path, std::string_view Text) {
    std::ofstream Out(Path, std::ios::binary);
    Out << Text;
}

// A 16-bit mono 48 kHz WAV of FrameCount silent frames.
std::vector<u8> SilentWav(u32 FrameCount = 0u) {
    std::vector<u8> Bytes;
    const auto PutText = [&](std::string_view Text) {
        Bytes.insert(Bytes.end(), Text.begin(), Text.end());
    };
    const auto PutU32 = [&](u32 Value) {
        for (u32 Shift = 0; Shift < 32u; Shift += 8u) {
            Bytes.push_back(static_cast<u8>(Value >> Shift));
        }
    };
    const auto PutU16 = [&](u32 Value) {
        Bytes.push_back(static_cast<u8>(Value));
        Bytes.push_back(static_cast<u8>(Value >> 8u));
    };
    PutText("RIFF");
    PutU32(36u + (FrameCount * 2u));
    PutText("WAVEfmt ");
    PutU32(16u);
    PutU16(1u);
    PutU16(1u);
    PutU32(48000u);
    PutU32(96000u);
    PutU16(2u);
    PutU16(16u);
    PutText("data");
    PutU32(FrameCount * 2u);
    Bytes.resize(Bytes.size() + (usize{FrameCount} * 2u), 0u);
    return Bytes;
}

}  // namespace

TEST_CASE("Cooker command line reads every option and names a bad one", "[cooker][cli]") {
    const core::Result<cooker::CookerCliOptions> Full = Parse({
        "--input",
        "models",
        "-o",
        "out",
        "--prefix",
        "engine://models/x",
        "--model",
        "m.gltf",
        "--model-prefix",
        "engine://models/m",
        "--no-lods",
        "--no-mips",
        "--force",
        "--json",
    });
    REQUIRE(Full);
    CHECK(Full->InputPath == "models");
    CHECK(Full->OutputCookedDirectory == "out");
    CHECK(Full->LogicalPrefix == "engine://models/x");
    CHECK(Full->ModelPath == "m.gltf");
    CHECK(Full->ModelPrefix == "engine://models/m");
    CHECK_FALSE(Full->GenerateLods);
    CHECK_FALSE(Full->GenerateMipmaps);
    CHECK(Full->ForceRecook);
    CHECK(Full->PrintJson);
    CHECK_FALSE(Full->ShowHelp);

    const core::Result<cooker::CookerCliOptions> Short = Parse({"-i", "a.gltf"});
    REQUIRE(Short);
    CHECK(Short->InputPath == "a.gltf");
    CHECK(Short->OutputCookedDirectory == "content/cooked");
    CHECK(Short->GenerateLods);
    CHECK_FALSE(Short->PrintJson);

    const core::Result<cooker::CookerCliOptions> Help = Parse({"--json", "-h", "--bogus"});
    REQUIRE(Help);
    CHECK(Help->ShowHelp);
    CHECK(Help->PrintJson);

    CheckFails(Parse({"--input", "a.gltf", "--bogus"}), core::ErrorCode::InvalidData, "Unknown option: '--bogus'");
    CheckFails(Parse({"--input"}), core::ErrorCode::InvalidData, "Missing value for '--input'");
    CheckFails(Parse({"-i", "a.gltf", "--model-prefix"}), core::ErrorCode::InvalidData, "'--model-prefix'");
    CheckFails(Parse({"--force"}), core::ErrorCode::InvalidData, "--input <FILE|DIR> is required");
    CheckFails(Parse({}), core::ErrorCode::InvalidData, "--input <FILE|DIR> is required");
    CheckFails(Parse({"-i", "bin", "--package", "demo"}), core::ErrorCode::InvalidData, "--package needs --output");
}

TEST_CASE("Image decoding and texture cooking fail with the reason", "[cooker][texture]") {
    CheckFails(cooker::DecodeImageBytes({}), core::ErrorCode::InvalidData, "empty");
    const std::array<u8, 4> Garbage{1u, 2u, 3u, 4u};
    const core::Result<cooker::DecodedImageRgba> Undecodable = cooker::DecodeImageBytes(Garbage);
    REQUIRE_FALSE(Undecodable);
    // stb_image's own reason, not the fallback text used when it gives none.
    CHECK(Undecodable.error().Message != "stbi_load_from_memory failed");

    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_image");
    CheckFails(
        cooker::DecodeImageFile((Temporary.Path / "missing.png").string()),
        core::ErrorCode::IoFailed,
        "Could not open image file"
    );
    WriteFile(Temporary.Path / "empty.png", "");
    CheckFails(
        cooker::DecodeImageFile((Temporary.Path / "empty.png").string()),
        core::ErrorCode::InvalidData,
        "Image file is empty"
    );

    CheckFails(
        cooker::CookDecodedTexture({}, cooker::TextureSemantic::BaseColorSrgb, core::Uuid{}),
        core::ErrorCode::InvalidData,
        "zero-sized"
    );
    const cooker::DecodedImageRgba Short{.Width = 2, .Height = 2, .PixelsRgba8 = {1u, 2u, 3u}};
    CheckFails(
        cooker::CookDecodedTexture(Short, cooker::TextureSemantic::LinearData, core::Uuid{}),
        core::ErrorCode::InvalidData,
        "size mismatch"
    );
    CheckFails(
        cooker::CookTextureFromBytes({}, cooker::TextureSemantic::LinearData, core::Uuid{}),
        core::ErrorCode::InvalidData,
        "empty"
    );

    const std::string Out = (Temporary.Path / "cooked").string();
    CheckFails(
        cooker::CookImageFile((Temporary.Path / "missing.png").string(), Out, "", true, false),
        core::ErrorCode::IoFailed,
        "cannot open image"
    );
    // The image's path goes in front of the decoder's reason.
    WriteFile(Temporary.Path / "bad.png", "not a png");
    const core::Result<cooker::ImageCookSummary> Bad =
        cooker::CookImageFile((Temporary.Path / "bad.png").string(), Out, "", true, false);
    REQUIRE_FALSE(Bad);
    CHECK(Bad.error().Code == core::ErrorCode::InvalidData);
    CHECK(Bad.error().Message.find("bad.png: ") != std::string::npos);
}

TEST_CASE("Audio decoding and cooking fail with the reason", "[cooker][audio]") {
    CheckFails(cooker::DecodeAudioSource({}, ".wav"), core::ErrorCode::InvalidData, "audio file is empty");
    const std::array<u8, 8> Garbage{1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u};
    CheckFails(cooker::DecodeAudioSource(Garbage, ".OGG"), core::ErrorCode::InvalidData, "OGG Vorbis");
    CheckFails(cooker::DecodeAudioSource(Garbage, ".wav"), core::ErrorCode::InvalidData, "unsupported or corrupt");
    CheckFails(cooker::DecodeAudioSource(SilentWav(), ".wav"), core::ErrorCode::InvalidData, "decoded to no samples");

    const cooker::DecodedAudio ThreeChannels{.Channels = 3, .Samples = {0.0f, 0.0f, 0.0f}};
    CheckFails(cooker::CookAudioData(ThreeChannels, core::Uuid{}), core::ErrorCode::InvalidData, "got 3 channels");
    CheckFails(cooker::CookAudioData({}, core::Uuid{}), core::ErrorCode::InvalidData, "1 or 2 channel");

    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_audio");
    const std::string Out = (Temporary.Path / "cooked").string();
    CheckFails(
        cooker::CookAudioFile((Temporary.Path / "missing.wav").string(), Out),
        core::ErrorCode::IoFailed,
        "cannot open audio source"
    );
    CheckFails(
        cooker::CookAudioFile((Temporary.Path / "missing.wav").string(), Out, {.LogicalKey = "music/x"}),
        core::ErrorCode::InvalidData,
        "content root"
    );
    WriteFile(Temporary.Path / "bad.wav", "not audio at all");
    const core::Result<cooker::AudioCookSummary> Bad =
        cooker::CookAudioFile((Temporary.Path / "bad.wav").string(), Out);
    REQUIRE_FALSE(Bad);
    CHECK(Bad.error().Message.find("bad.wav: ") != std::string::npos);
}

TEST_CASE("A cook names the cooked file or manifest it cannot write", "[cooker][audio]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_write");
    const std::vector<u8> Wav = SilentWav(480u);
    const std::filesystem::path Source = Temporary.Path / "tone.wav";
    WriteFile(Source, std::string_view(reinterpret_cast<const char*>(Wav.data()), Wav.size()));

    // The output directory is a file, so the cooked file has no folder to go in.
    const std::filesystem::path FileNotFolder = Temporary.Path / "not_a_folder";
    WriteFile(FileNotFolder, "x");
    CheckFails(
        cooker::CookAudioFile(Source.string(), FileNotFolder.string()),
        core::ErrorCode::IoFailed,
        "failed writing cooked file"
    );

    // A folder with a file in it, named like the manifest, cannot be replaced by the manifest.
    const std::filesystem::path Cooked = Temporary.Path / "cooked";
    std::filesystem::create_directories(Cooked / "asset_manifest.json");
    WriteFile(Cooked / "asset_manifest.json" / "keep.txt", "x");
    CheckFails(
        cooker::CookAudioFile(Source.string(), Cooked.string()),
        core::ErrorCode::IoFailed,
        "failed writing manifest"
    );
}

TEST_CASE("Mesh, skeleton and animation cooking refuse empty data", "[cooker]") {
    CheckFails(cooker::CookMeshData({}, core::Uuid{}), core::ErrorCode::InvalidData, "empty vertices");
    cooker::RawMeshCookInput OutOfRange{};
    OutOfRange.Vertices.resize(3);
    OutOfRange.Indices = {0u, 1u, 7u};
    OutOfRange.Submeshes = {{.FirstIndex = 0, .IndexCount = 3, .MaterialSlot = 0}};
    OutOfRange.MaterialSlotPaths = {"engine://models/x/mat_0"};
    CheckFails(cooker::CookMeshData(OutOfRange, core::Uuid{}), core::ErrorCode::InvalidData, "out of vertex bounds");
    cooker::RawMeshCookInput TooShort{};
    TooShort.Vertices.resize(3);
    TooShort.Indices = {0u, 1u, 2u};
    TooShort.Submeshes = {{.FirstIndex = 0, .IndexCount = 2, .MaterialSlot = 0}};
    CheckFails(cooker::CookMeshData(TooShort, core::Uuid{}), core::ErrorCode::InvalidData, "No valid submeshes");
    CheckFails(cooker::CookSkeletonData({}, core::Uuid{}), core::ErrorCode::InvalidData, "Skeleton must have");
    CheckFails(cooker::CookAnimationData({}, core::Uuid{}), core::ErrorCode::InvalidData, "empty channels");
    REQUIRE(cooker::CookMaterialData({}, core::Uuid{}));
}

TEST_CASE("glTF and VMD cooking name a missing or unreadable input", "[cooker]") {
    test::ScopedTemporaryDirectory Temporary("plana_cooker_errors_files");
    const std::string Out = (Temporary.Path / "cooked").string();
    CheckFails(
        cooker::CookGltfFile((Temporary.Path / "missing.gltf").string(), Out),
        core::ErrorCode::NotFound,
        "does not exist"
    );
    CheckFails(
        cooker::CookGltfFile((Temporary.Path / "missing.gltf").string(), Out, {.LogicalPrefix = "models/x"}),
        core::ErrorCode::InvalidData,
        "content root"
    );
    WriteFile(Temporary.Path / "broken.gltf", "{ not json");
    CheckFails(
        cooker::CookGltfFile((Temporary.Path / "broken.gltf").string(), Out),
        core::ErrorCode::InvalidData,
        "loadGltf failed"
    );

    const std::string Vmd = (Temporary.Path / "dance.vmd").string();
    const std::string Model = (Temporary.Path / "model.gltf").string();
    CheckFails(cooker::CookVmdFile(Vmd, Model, Out), core::ErrorCode::IoFailed, "cannot open motion");
    WriteFile(Temporary.Path / "dance.vmd", "Vocaloid Motion Data 0002");
    CheckFails(cooker::CookVmdFile(Vmd, Model, Out), core::ErrorCode::IoFailed, "cannot open model");
    CheckFails(
        cooker::CookVmdFile(Vmd, Model, Out, {.ModelPrefix = "models/m"}),
        core::ErrorCode::InvalidData,
        "content root"
    );
    WriteFile(Temporary.Path / "model.gltf", "{}");
    const core::Result<cooker::VmdCookSummary> Short = cooker::CookVmdFile(Vmd, Model, Out);
    REQUIRE_FALSE(Short);
    CHECK(Short.error().Code == core::ErrorCode::InvalidData);
    CHECK(Short.error().Message.find("dance.vmd: not a VMD file") != std::string::npos);
}

TEST_CASE("VMD baking names what is wrong with the motion bytes", "[cooker][anim]") {
    using namespace std::string_view_literals;
    const auto Bake = [](std::string_view Bytes) {
        return cooker::BakeVmdMotion(
            std::span(reinterpret_cast<const u8*>(Bytes.data()), Bytes.size()),
            R"({"extras": {"mmd": {"bones": []}}})"
        );
    };
    CheckFails(Bake("short"), core::ErrorCode::InvalidData, "too short");
    CheckFails(Bake(std::string(30, 'x')), core::ErrorCode::InvalidData, "bad signature");
    CheckFails(Bake("Vocaloid Motion Data 0002\0\0\0\0\0"sv), core::ErrorCode::InvalidData, "truncated VMD header");
    std::string Header("Vocaloid Motion Data 0002", 25);
    Header.resize(50, '\0');
    CheckFails(Bake(Header + "\x01\x02"), core::ErrorCode::InvalidData, "truncated section count");
    CheckFails(Bake(Header + std::string("\x05\x00\x00\x00", 4)), core::ErrorCode::InvalidData, "larger than the file");
    CheckFails(cooker::BakeVmdMotion({}, "not json"), core::ErrorCode::InvalidData, "too short");
}
#endif
