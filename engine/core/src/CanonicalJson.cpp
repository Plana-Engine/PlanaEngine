#include "plana/core/CanonicalJson.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/Types.h"

namespace plana::core {
namespace {

constexpr i32 MinFixedExponent = -5;
constexpr i32 MaxFixedExponent = 15;

// Shortest scientific text ("d.ddde+XX") of Value that parses back to the same T.
template <typename T>
[[nodiscard]] std::string ShortestScientific(T Value, i32 MaxPrecision) {
    std::array<char, 64> Buffer{};
    std::string_view Best;
    for (i32 Precision = 0; Precision <= MaxPrecision; ++Precision) {
        const std::to_chars_result Written = std::to_chars(
            Buffer.data(),
            Buffer.data() + Buffer.size(),
            Value,
            std::chars_format::scientific,
            Precision
        );
        if (Written.ec != std::errc{}) {
            break;
        }
        Best = std::string_view(Buffer.data(), static_cast<usize>(Written.ptr - Buffer.data()));
        T Parsed{};
        const std::from_chars_result Read =
            std::from_chars(Best.data(), Best.data() + Best.size(), Parsed, std::chars_format::scientific);
        if (Read.ec == std::errc{} && Parsed == Value) {
            break;
        }
    }
    return std::string(Best);
}

[[nodiscard]] std::string FormatFloat(double Value) {
    if (!std::isfinite(Value)) {
        return "null";
    }
    if (Value == 0.0) {
        return "0.0";
    }
    const bool Negative = Value < 0.0;
    const double Magnitude = std::fabs(Value);
    const bool ExactF32 = Magnitude <= static_cast<double>(std::numeric_limits<f32>::max()) &&
        static_cast<double>(static_cast<f32>(Magnitude)) == Magnitude;
    const std::string Scientific =
        ExactF32 ? ShortestScientific(static_cast<f32>(Magnitude), 8) : ShortestScientific(Magnitude, 16);

    const usize ExponentPosition = Scientific.find('e');
    std::string Digits;
    for (usize Index = 0; Index < ExponentPosition; ++Index) {
        if (Scientific[Index] != '.') {
            Digits.push_back(Scientific[Index]);
        }
    }
    while (Digits.size() > 1 && Digits.back() == '0') {
        Digits.pop_back();
    }
    i32 Exponent = 0;
    const char* ExponentBegin = Scientific.data() + ExponentPosition + 1;
    if (*ExponentBegin == '+') {
        ++ExponentBegin;
    }
    (void)std::from_chars(ExponentBegin, Scientific.data() + Scientific.size(), Exponent);

    std::string Out = Negative ? "-" : "";
    if (Exponent >= MinFixedExponent && Exponent <= MaxFixedExponent) {
        if (Exponent >= 0) {
            const usize IntLength = static_cast<usize>(Exponent) + 1;
            if (Digits.size() <= IntLength) {
                Out += Digits;
                Out.append(IntLength - Digits.size(), '0');
                Out += ".0";
            } else {
                Out += Digits.substr(0, IntLength);
                Out += '.';
                Out += Digits.substr(IntLength);
            }
        } else {
            Out += "0.";
            Out.append(static_cast<usize>(-Exponent - 1), '0');
            Out += Digits;
        }
    } else {
        Out += Digits[0];
        Out += '.';
        Out += Digits.size() > 1 ? Digits.substr(1) : std::string("0");
        Out += 'e';
        Out += std::to_string(Exponent);
    }
    return Out;
}

[[nodiscard]] bool IsScalar(const nlohmann::json& Value) {
    return !Value.is_object() && !Value.is_array();
}

[[nodiscard]] bool FitsOnOneLine(const nlohmann::json& Value) {
    if (IsScalar(Value) || Value.empty()) {
        return true;
    }
    return Value.is_array() && std::ranges::all_of(Value, [](const nlohmann::json& Element) {
               return IsScalar(Element);
           });
}

void WriteScalar(const nlohmann::json& Value, std::string& Out) {
    if (Value.is_number_float()) {
        Out += FormatFloat(Value.get<double>());
    } else {
        Out += Value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
    }
}

void WriteValue(const nlohmann::json& Value, usize Indent, std::string& Out) {
    if (IsScalar(Value)) {
        WriteScalar(Value, Out);
        return;
    }
    if (Value.empty()) {
        Out += Value.is_object() ? "{}" : "[]";
        return;
    }
    if (Value.is_array() && FitsOnOneLine(Value)) {
        Out += '[';
        bool First = true;
        for (const nlohmann::json& Element : Value) {
            if (!First) {
                Out += ", ";
            }
            First = false;
            WriteScalar(Element, Out);
        }
        Out += ']';
        return;
    }

    const std::string ChildIndent(Indent + 2, ' ');
    if (Value.is_array()) {
        Out += "[\n";
        usize Index = 0;
        for (const nlohmann::json& Element : Value) {
            Out += ChildIndent;
            WriteValue(Element, Indent + 2, Out);
            Out += ++Index < Value.size() ? ",\n" : "\n";
        }
        Out.append(Indent, ' ');
        Out += ']';
        return;
    }

    std::vector<std::pair<const std::string*, const nlohmann::json*>> Entries;
    Entries.reserve(Value.size());
    for (const auto& [Key, Child] : Value.items()) {
        Entries.emplace_back(&Key, &Child);
    }
    std::ranges::stable_sort(Entries, [](const auto& Lhs, const auto& Rhs) {
        const bool LhsInline = FitsOnOneLine(*Lhs.second);
        const bool RhsInline = FitsOnOneLine(*Rhs.second);
        if (LhsInline != RhsInline) {
            return LhsInline;
        }
        return *Lhs.first < *Rhs.first;
    });

    Out += "{\n";
    for (usize Index = 0; Index < Entries.size(); ++Index) {
        Out += ChildIndent;
        Out += nlohmann::json(*Entries[Index].first).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        Out += ": ";
        WriteValue(*Entries[Index].second, Indent + 2, Out);
        Out += Index + 1 < Entries.size() ? ",\n" : "\n";
    }
    Out.append(Indent, ' ');
    Out += '}';
}

}  // namespace

std::string ToCanonicalJsonText(const Json& Value) {
    const nlohmann::json Text = Value;
    std::string Out;
    WriteValue(Text, 0, Out);
    Out += '\n';
    return Out;
}

std::string ToCompactJsonText(const Json& Value) {
    const nlohmann::json Text = Value;
    return Text.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

}  // namespace plana::core
