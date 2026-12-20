#include "plana/core/CanonicalJson.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <limits>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::core {
namespace {

constexpr i32 MinFixedExponent = -5;
constexpr i32 MaxFixedExponent = 15;

// Keys that say what an object is come first, in this order (scripts/check/format_json.py LEAD_KEYS).
constexpr std::array<std::string_view, 5> LeadKeys{"schema_version", "name", "type", "do", "tool"};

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

[[nodiscard]] std::string DumpWithNlohmann(const nlohmann::json& Value) {
    return Value.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
}

[[nodiscard]] bool IsScalar(const Json& Value) {
    return !Value.IsObject() && !Value.IsArray();
}

[[nodiscard]] usize LeadRank(const std::string& Key) {
    return static_cast<usize>(std::ranges::find(LeadKeys, Key) - LeadKeys.begin());
}

[[nodiscard]] bool FitsOnOneLine(const Json& Value) {
    if (IsScalar(Value) || Value.IsEmpty()) {
        return true;
    }
    return Value.IsArray() && std::ranges::all_of(Value.Elements(), [](const Json& Element) {
               return IsScalar(Element);
           });
}

void WriteScalar(const Json& Value, bool Canonical, std::string& Out) {
    switch (Value.GetKind()) {
        case Json::Kind::Null:
            Out += "null";
            return;
        case Json::Kind::Bool:
            Out += Value.AsBool().value_or(false) ? "true" : "false";
            return;
        case Json::Kind::Integer:
            Out += std::to_string(Value.AsI64().value_or(0));
            return;
        case Json::Kind::Unsigned:
            Out += std::to_string(Value.AsU64().value_or(0));
            return;
        case Json::Kind::Number: {
            const std::optional<f64> Number = Value.AsF64();
            if (!Number.has_value()) {
                Out += "null";
            } else {
                Out += Canonical ? FormatFloat(*Number) : DumpWithNlohmann(*Number);
            }
            return;
        }
        case Json::Kind::String:
            Out += DumpWithNlohmann(*Value.AsString());
            return;
        case Json::Kind::Array:
        case Json::Kind::Object:
            return;
    }
}

void WriteCompact(const Json& Value, std::string& Out) {
    if (Value.IsArray()) {
        Out += '[';
        bool First = true;
        for (const Json& Element : Value.Elements()) {
            if (!First) {
                Out += ',';
            }
            First = false;
            WriteCompact(Element, Out);
        }
        Out += ']';
        return;
    }
    if (Value.IsObject()) {
        Out += '{';
        bool First = true;
        for (const auto& [Key, Member] : Value.Members()) {
            if (!First) {
                Out += ',';
            }
            First = false;
            Out += DumpWithNlohmann(Key);
            Out += ':';
            WriteCompact(Member, Out);
        }
        Out += '}';
        return;
    }
    WriteScalar(Value, false, Out);
}

void WriteValue(const Json& Value, usize Indent, std::string& Out) {
    if (IsScalar(Value)) {
        WriteScalar(Value, true, Out);
        return;
    }
    if (Value.IsEmpty()) {
        Out += Value.IsObject() ? "{}" : "[]";
        return;
    }
    if (Value.IsArray() && FitsOnOneLine(Value)) {
        Out += '[';
        bool First = true;
        for (const Json& Element : Value.Elements()) {
            if (!First) {
                Out += ", ";
            }
            First = false;
            WriteScalar(Element, true, Out);
        }
        Out += ']';
        return;
    }

    const std::string ChildIndent(Indent + 2, ' ');
    if (Value.IsArray()) {
        Out += "[\n";
        usize Index = 0;
        for (const Json& Element : Value.Elements()) {
            Out += ChildIndent;
            WriteValue(Element, Indent + 2, Out);
            Out += ++Index < Value.Size() ? ",\n" : "\n";
        }
        Out.append(Indent, ' ');
        Out += ']';
        return;
    }

    std::vector<std::pair<const std::string*, const Json*>> Entries;
    Entries.reserve(Value.Size());
    for (const auto& [Key, Child] : Value.Members()) {
        Entries.emplace_back(&Key, &Child);
    }
    std::ranges::stable_sort(Entries, [](const auto& Lhs, const auto& Rhs) {
        const usize LhsRank = LeadRank(*Lhs.first);
        const usize RhsRank = LeadRank(*Rhs.first);
        if (LhsRank != RhsRank) {
            return LhsRank < RhsRank;
        }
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
        Out += DumpWithNlohmann(*Entries[Index].first);
        Out += ": ";
        WriteValue(*Entries[Index].second, Indent + 2, Out);
        Out += Index + 1 < Entries.size() ? ",\n" : "\n";
    }
    Out.append(Indent, ' ');
    Out += '}';
}

}  // namespace

std::string ToCanonicalJsonText(const Json& Value) {
    std::string Out;
    WriteValue(Value, 0, Out);
    Out += '\n';
    return Out;
}

std::string ToCompactJsonText(const Json& Value) {
    std::string Out;
    WriteCompact(Value, Out);
    return Out;
}

}  // namespace plana::core
