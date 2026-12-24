#include "plana/launcher/Sha256.h"

#include <algorithm>
#include <array>
#include <bit>
#include <format>
#include <fstream>
#include <vector>

#include "plana/platform/FileUtility.h"

namespace plana::launcher {

namespace {

constexpr std::array<u32, 64> RoundConstants{
    0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU, 0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U,
    0xd807aa98U, 0x12835b01U, 0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U, 0xc19bf174U,
    0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU, 0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU,
    0x983e5152U, 0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U, 0x06ca6351U, 0x14292967U,
    0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU, 0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
    0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U, 0xd6990624U, 0xf40e3585U, 0x106aa070U,
    0x19a4c116U, 0x1e376c08U, 0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU, 0x682e6ff3U,
    0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U, 0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U,
};

constexpr usize BlockSize = 64;

class Sha256Stream final {
public:
    void Append(std::span<const u8> Bytes) {
        TotalBytes += Bytes.size();
        while (!Bytes.empty()) {
            const usize Taken = std::min(Bytes.size(), BlockSize - BlockFill);
            std::ranges::copy(Bytes.first(Taken), Block.begin() + static_cast<std::ptrdiff_t>(BlockFill));
            BlockFill += Taken;
            Bytes = Bytes.subspan(Taken);
            if (BlockFill == BlockSize) {
                ProcessBlock();
                BlockFill = 0;
            }
        }
    }

    [[nodiscard]] std::string FinishHex() {
        const u64 BitCount = TotalBytes * 8U;
        constexpr std::array<u8, 1> EndMark{0x80U};
        constexpr std::array<u8, 1> Zero{0U};
        Append(EndMark);
        while (BlockFill != BlockSize - sizeof(u64)) {
            Append(Zero);
        }
        std::array<u8, sizeof(u64)> Length{};
        for (usize Index = 0; Index < Length.size(); ++Index) {
            Length[Index] = static_cast<u8>(BitCount >> (56U - 8U * Index));
        }
        Append(Length);
        std::string Hex;
        for (const u32 Word : Digest) {
            Hex += std::format("{:08x}", Word);
        }
        return Hex;
    }

private:
    void ProcessBlock() {
        std::array<u32, 64> Words{};
        for (usize Index = 0; Index < 16; ++Index) {
            Words[Index] = (static_cast<u32>(Block[Index * 4]) << 24U) |
                (static_cast<u32>(Block[Index * 4 + 1]) << 16U) | (static_cast<u32>(Block[Index * 4 + 2]) << 8U) |
                static_cast<u32>(Block[Index * 4 + 3]);
        }
        for (usize Index = 16; Index < Words.size(); ++Index) {
            const u32 Low = Words[Index - 15];
            const u32 High = Words[Index - 2];
            const u32 LowMix = std::rotr(Low, 7) ^ std::rotr(Low, 18) ^ (Low >> 3U);
            const u32 HighMix = std::rotr(High, 17) ^ std::rotr(High, 19) ^ (High >> 10U);
            Words[Index] = Words[Index - 16] + LowMix + Words[Index - 7] + HighMix;
        }
        auto [A, B, C, D, E, F, G, H] = Digest;
        for (usize Index = 0; Index < Words.size(); ++Index) {
            const u32 Choice = (E & F) ^ (~E & G);
            const u32 Majority = (A & B) ^ (A & C) ^ (B & C);
            const u32 First = H + (std::rotr(E, 6) ^ std::rotr(E, 11) ^ std::rotr(E, 25)) + Choice +
                RoundConstants[Index] + Words[Index];
            const u32 Second = (std::rotr(A, 2) ^ std::rotr(A, 13) ^ std::rotr(A, 22)) + Majority;
            H = G;
            G = F;
            F = E;
            E = D + First;
            D = C;
            C = B;
            B = A;
            A = First + Second;
        }
        const std::array<u32, 8> Added{A, B, C, D, E, F, G, H};
        for (usize Index = 0; Index < Digest.size(); ++Index) {
            Digest[Index] += Added[Index];
        }
    }

    std::array<u32, 8> Digest{
        0x6a09e667U,
        0xbb67ae85U,
        0x3c6ef372U,
        0xa54ff53aU,
        0x510e527fU,
        0x9b05688cU,
        0x1f83d9abU,
        0x5be0cd19U,
    };
    std::array<u8, BlockSize> Block{};
    usize BlockFill = 0;
    u64 TotalBytes = 0;
};

}  // namespace

std::string Sha256Hex(std::span<const u8> Bytes) {
    Sha256Stream Stream;
    Stream.Append(Bytes);
    return Stream.FinishHex();
}

core::Result<std::string> Sha256HexOfFile(const std::filesystem::path& Path) {
    std::ifstream File(Path, std::ios::binary);
    if (!File) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("cannot open {}", platform::PathToUtf8(Path)));
    }
    constexpr usize ChunkSize = 1U << 20U;
    std::vector<u8> Chunk(ChunkSize);
    Sha256Stream Stream;
    while (File) {
        File.read(reinterpret_cast<char*>(Chunk.data()), static_cast<std::streamsize>(Chunk.size()));
        Stream.Append(std::span(Chunk).first(static_cast<usize>(File.gcount())));
    }
    if (File.bad()) {
        return core::Fail(core::ErrorCode::IoFailed, std::format("cannot read {}", platform::PathToUtf8(Path)));
    }
    return Stream.FinishHex();
}

}  // namespace plana::launcher
