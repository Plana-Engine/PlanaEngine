#pragma once

#include <algorithm>
#include <cmath>
#include <concepts>
#include <optional>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/BitStream.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Math.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"

namespace plana::core {

inline constexpr usize MaxBinaryTextLength = 4096;
inline constexpr usize MaxBinaryListLength = 4096;

// How a value travels between machines, in few bits. Numbers are rounded to a multiple of Precision; 0 keeps every bit.
// Read refuses what the type cannot hold, such as an unknown enum value or a number that is not finite.
template <typename ValueType>
struct BinaryCodec;

template <>
struct BinaryCodec<bool> {
    static void Write(BitWriter& Writer, bool Value, f64) {
        Writer.WriteBool(Value);
    }
    [[nodiscard]] static bool Read(BitReader& Reader, bool& OutValue, f64) noexcept {
        OutValue = Reader.ReadBool();
        return !Reader.HasFailed();
    }
};

template <typename IntegerType>
    requires(std::integral<IntegerType> && !std::same_as<IntegerType, bool>)
struct BinaryCodec<IntegerType> {
    static void Write(BitWriter& Writer, IntegerType Value, f64) {
        if constexpr (std::is_signed_v<IntegerType>) {
            Writer.WriteSigned(Value);
        } else {
            Writer.WriteUnsigned(Value);
        }
    }
    [[nodiscard]] static bool Read(BitReader& Reader, IntegerType& OutValue, f64) noexcept {
        const auto Number = [&Reader]() {
            if constexpr (std::is_signed_v<IntegerType>) {
                return Reader.ReadSigned();
            } else {
                return Reader.ReadUnsigned();
            }
        }();
        OutValue = static_cast<IntegerType>(Number);
        return !Reader.HasFailed() && std::in_range<IntegerType>(Number);
    }
};

void WriteNumber(BitWriter& Writer, f32 Value, f64 Precision);
void WriteNumber(BitWriter& Writer, f64 Value, f64 Precision);
[[nodiscard]] bool ReadNumber(BitReader& Reader, f32& OutValue, f64 Precision) noexcept;
[[nodiscard]] bool ReadNumber(BitReader& Reader, f64& OutValue, f64 Precision) noexcept;

template <std::floating_point NumberType>
struct BinaryCodec<NumberType> {
    static void Write(BitWriter& Writer, NumberType Value, f64 Precision) {
        WriteNumber(Writer, Value, Precision);
    }
    [[nodiscard]] static bool Read(BitReader& Reader, NumberType& OutValue, f64 Precision) noexcept {
        return ReadNumber(Reader, OutValue, Precision);
    }
};

template <typename AngleType>
    requires(std::same_as<AngleType, Degrees> || std::same_as<AngleType, Radians>)
struct BinaryCodec<AngleType> {
    static void Write(BitWriter& Writer, AngleType Value, f64 Precision) {
        WriteNumber(Writer, Value.Value, Precision);
    }
    [[nodiscard]] static bool Read(BitReader& Reader, AngleType& OutValue, f64 Precision) noexcept {
        return ReadNumber(Reader, OutValue.Value, Precision);
    }
};

template <typename VectorType>
    requires(
        std::same_as<VectorType, Vec2> || std::same_as<VectorType, Vec3> || std::same_as<VectorType, Vec4> ||
        std::same_as<VectorType, DVec3>
    )
struct BinaryCodec<VectorType> {
    static void Write(BitWriter& Writer, const VectorType& Value, f64 Precision) {
        for (glm::length_t Axis = 0; Axis < VectorType::length(); ++Axis) {
            WriteNumber(Writer, Value[Axis], Precision);
        }
    }
    [[nodiscard]] static bool Read(BitReader& Reader, VectorType& OutValue, f64 Precision) noexcept {
        for (glm::length_t Axis = 0; Axis < VectorType::length(); ++Axis) {
            if (!ReadNumber(Reader, OutValue[Axis], Precision)) {
                return false;
            }
        }
        return true;
    }
};

template <>
struct BinaryCodec<WorldPosition64> {
    static void Write(BitWriter& Writer, const WorldPosition64& Value, f64 Precision) {
        BinaryCodec<DVec3>::Write(Writer, Value.ToDVec3(), Precision);
    }
    [[nodiscard]] static bool Read(BitReader& Reader, WorldPosition64& OutValue, f64 Precision) noexcept {
        DVec3 Position{};
        const bool Valid = BinaryCodec<DVec3>::Read(Reader, Position, Precision);
        OutValue = WorldPosition64{Position};
        return Valid;
    }
};

// It comes back as a unit quaternion, maybe with the opposite sign, which turns the same way.
template <>
struct BinaryCodec<Quat> {
    static void Write(BitWriter& Writer, const Quat& Value, f64 Precision);
    [[nodiscard]] static bool Read(BitReader& Reader, Quat& OutValue, f64 Precision) noexcept;
};

template <>
struct BinaryCodec<Uuid> {
    static void Write(BitWriter& Writer, const Uuid& Value, f64 = 0.0);
    [[nodiscard]] static bool Read(BitReader& Reader, Uuid& OutValue, f64 = 0.0) noexcept;
};

template <>
struct BinaryCodec<std::string> {
    static void Write(BitWriter& Writer, const std::string& Value, f64 = 0.0) {
        Writer.WriteText(Value);
    }
    [[nodiscard]] static bool Read(BitReader& Reader, std::string& OutValue, f64 = 0.0) {
        OutValue = Reader.ReadText(MaxBinaryTextLength);
        return !Reader.HasFailed();
    }
};

template <>
struct BinaryCodec<StringId> {
    static void Write(BitWriter& Writer, StringId Value, f64 = 0.0) {
        Writer.WriteText(Value.GetText());
    }
    [[nodiscard]] static bool Read(BitReader& Reader, StringId& OutValue, f64 = 0.0) {
        OutValue = StringId::FromText(Reader.ReadText(MaxBinaryTextLength));
        return !Reader.HasFailed();
    }
};

template <typename EnumType>
    requires std::is_enum_v<EnumType>
struct BinaryCodec<EnumType> {
    static constexpr u32 IndexBits = BitsFor(EnumValues<EnumType>.size() - 1u);

    static void Write(BitWriter& Writer, EnumType Value, f64) {
        const auto Found = std::ranges::find(EnumValues<EnumType>, Value);
        Writer.WriteBits(static_cast<u64>(Found - EnumValues<EnumType>.begin()), IndexBits);
    }
    [[nodiscard]] static bool Read(BitReader& Reader, EnumType& OutValue, f64) noexcept {
        const u64 Index = Reader.ReadBits(IndexBits);
        if (Reader.HasFailed() || Index >= EnumValues<EnumType>.size()) {
            return false;
        }
        OutValue = EnumValues<EnumType>[Index];
        return true;
    }
};

template <typename ValueType>
struct BinaryCodec<std::optional<ValueType>> {
    static void Write(BitWriter& Writer, const std::optional<ValueType>& Value, f64 Precision) {
        Writer.WriteBool(Value.has_value());
        if (Value.has_value()) {
            BinaryCodec<ValueType>::Write(Writer, *Value, Precision);
        }
    }
    [[nodiscard]] static bool Read(BitReader& Reader, std::optional<ValueType>& OutValue, f64 Precision) {
        OutValue.reset();
        return !Reader.ReadBool() || BinaryCodec<ValueType>::Read(Reader, OutValue.emplace(), Precision);
    }
};

template <typename ElementType>
struct BinaryCodec<std::vector<ElementType>> {
    static void Write(BitWriter& Writer, const std::vector<ElementType>& Value, f64 Precision) {
        Writer.WriteUnsigned(Value.size());
        for (const ElementType& Element : Value) {
            BinaryCodec<ElementType>::Write(Writer, Element, Precision);
        }
    }
    [[nodiscard]] static bool Read(BitReader& Reader, std::vector<ElementType>& OutValue, f64 Precision) {
        const usize Count = Reader.ReadUnsigned(MaxBinaryListLength);
        OutValue.clear();
        for (usize Index = 0; Index < Count; ++Index) {
            ElementType Element{};
            if (!BinaryCodec<ElementType>::Read(Reader, Element, Precision)) {
                return false;
            }
            OutValue.push_back(std::move(Element));
        }
        return !Reader.HasFailed();
    }
};

}  // namespace plana::core
