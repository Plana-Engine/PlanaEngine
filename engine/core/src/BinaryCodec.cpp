#include "plana/core/BinaryCodec.h"

#include <array>
#include <bit>
#include <limits>

namespace plana::core {

namespace {

constexpr f64 LargestStepCount = 4.0e18;

template <typename BitsType, typename NumberType>
void WriteRounded(BitWriter& Writer, NumberType Value, f64 Precision) {
    const NumberType Finite = std::isfinite(Value) ? Value : NumberType{0};
    if (Precision <= 0.0) {
        Writer.WriteBits(std::bit_cast<BitsType>(Finite), std::numeric_limits<BitsType>::digits);
        return;
    }
    const f64 Steps = std::round(static_cast<f64>(Finite) / Precision);
    Writer.WriteSigned(static_cast<i64>(std::clamp(Steps, -LargestStepCount, LargestStepCount)));
}

template <typename BitsType, typename NumberType>
[[nodiscard]] bool ReadRounded(BitReader& Reader, NumberType& OutValue, f64 Precision) noexcept {
    if (Precision <= 0.0) {
        OutValue =
            std::bit_cast<NumberType>(static_cast<BitsType>(Reader.ReadBits(std::numeric_limits<BitsType>::digits)));
    } else {
        OutValue = static_cast<NumberType>(static_cast<f64>(Reader.ReadSigned()) * Precision);
    }
    return !Reader.HasFailed() && std::isfinite(OutValue);
}

// The largest of the four parts follows from the other three, which stay within +-1/sqrt(2).
constexpr f64 LargestSmallPart = 0.70710678118654752440;
constexpr f64 FinestRotationPrecision = 1.0e-6;

[[nodiscard]] u64 StepsToEdge(f64 Precision) noexcept {
    return static_cast<u64>(std::ceil(LargestSmallPart / std::max(Precision, FinestRotationPrecision)));
}

}  // namespace

void WriteNumber(BitWriter& Writer, f32 Value, f64 Precision) {
    WriteRounded<u32>(Writer, Value, Precision);
}

void WriteNumber(BitWriter& Writer, f64 Value, f64 Precision) {
    WriteRounded<u64>(Writer, Value, Precision);
}

bool ReadNumber(BitReader& Reader, f32& OutValue, f64 Precision) noexcept {
    return ReadRounded<u32>(Reader, OutValue, Precision);
}

bool ReadNumber(BitReader& Reader, f64& OutValue, f64 Precision) noexcept {
    return ReadRounded<u64>(Reader, OutValue, Precision);
}

void BinaryCodec<Quat>::Write(BitWriter& Writer, const Quat& Value, f64 Precision) {
    const f64 Length = std::sqrt(static_cast<f64>(glm::dot(Value, Value)));
    const bool Usable = std::isfinite(Length) && Length > 1.0e-6;
    std::array<f64, 4> Parts{1.0, 0.0, 0.0, 0.0};
    if (Usable) {
        Parts = {Value.w / Length, Value.x / Length, Value.y / Length, Value.z / Length};
    }
    usize Largest = 0;
    for (usize Index = 1; Index < Parts.size(); ++Index) {
        if (std::abs(Parts[Index]) > std::abs(Parts[Largest])) {
            Largest = Index;
        }
    }
    const f64 Sign = Parts[Largest] < 0.0 ? -1.0 : 1.0;
    const u64 Edge = StepsToEdge(Precision);
    const u32 PartBits = BitsFor(2u * Edge);
    Writer.WriteBits(Largest, 2u);
    for (usize Index = 0; Index < Parts.size(); ++Index) {
        if (Index != Largest) {
            const f64 Steps = std::round(Sign * Parts[Index] / LargestSmallPart * static_cast<f64>(Edge));
            const auto FromLowerEdge = static_cast<u64>(std::max(Steps + static_cast<f64>(Edge), 0.0));
            Writer.WriteBits(std::min(FromLowerEdge, 2u * Edge), PartBits);
        }
    }
}

bool BinaryCodec<Quat>::Read(BitReader& Reader, Quat& OutValue, f64 Precision) noexcept {
    const u64 Edge = StepsToEdge(Precision);
    const u32 PartBits = BitsFor(2u * Edge);
    const usize Largest = Reader.ReadBits(2u);
    std::array<f64, 4> Parts{};
    f64 Rest = 1.0;
    bool InRange = true;
    for (usize Index = 0; Index < Parts.size(); ++Index) {
        if (Index != Largest) {
            const u64 FromLowerEdge = Reader.ReadBits(PartBits);
            InRange = InRange && FromLowerEdge <= 2u * Edge;
            Parts[Index] =
                (static_cast<f64>(FromLowerEdge) - static_cast<f64>(Edge)) / static_cast<f64>(Edge) * LargestSmallPart;
            Rest -= Parts[Index] * Parts[Index];
        }
    }
    Parts[Largest] = std::sqrt(std::max(Rest, 0.0));
    if (Reader.HasFailed() || !InRange) {
        return false;
    }
    OutValue = glm::normalize(
        Quat{
            static_cast<f32>(Parts[0]),
            static_cast<f32>(Parts[1]),
            static_cast<f32>(Parts[2]),
            static_cast<f32>(Parts[3]),
        }
    );
    return true;
}

void BinaryCodec<Uuid>::Write(BitWriter& Writer, const Uuid& Value, f64) {
    Writer.WriteBool(Value.IsValid());
    if (Value.IsValid()) {
        Writer.WriteBits(Value.High, 64u);
        Writer.WriteBits(Value.Low, 64u);
    }
}

bool BinaryCodec<Uuid>::Read(BitReader& Reader, Uuid& OutValue, f64) noexcept {
    OutValue = Uuid{};
    if (Reader.ReadBool()) {
        OutValue.High = Reader.ReadBits(64u);
        OutValue.Low = Reader.ReadBits(64u);
    }
    return !Reader.HasFailed();
}

}  // namespace plana::core
