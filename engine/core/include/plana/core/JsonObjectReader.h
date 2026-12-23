#pragma once

#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"

namespace plana::core {

class JsonObjectReader final {
public:
    enum class UnknownKeys : u8 {
        Reject,
        Allow,
    };

    JsonObjectReader(const Json& InObject, std::string InPath, UnknownKeys InUnknownKeys = UnknownKeys::Reject);
    JsonObjectReader(Json&& InObject, std::string InPath, UnknownKeys InUnknownKeys = UnknownKeys::Reject) = delete;

    void Read(std::string_view Key, bool& InOutValue);
    void Read(std::string_view Key, f32& InOutValue);
    void Read(std::string_view Key, f64& InOutValue);
    void Read(std::string_view Key, i32& InOutValue);
    void Read(std::string_view Key, i64& InOutValue);
    void Read(std::string_view Key, u32& InOutValue);
    void Read(std::string_view Key, u64& InOutValue);
    void Read(std::string_view Key, std::string& InOutValue);
    void Read(std::string_view Key, StringId& InOutValue);
    void Read(std::string_view Key, Vec2& InOutValue);
    void Read(std::string_view Key, Vec3& InOutValue);
    void Read(std::string_view Key, Vec4& InOutValue);
    void Read(std::string_view Key, std::vector<std::string>& InOutValue);
    void Read(std::string_view Key, std::vector<f32>& InOutValue);
    void Read(std::string_view Key, std::vector<i32>& InOutValue);
    void Read(std::string_view Key, std::vector<u32>& InOutValue);
    void Read(std::string_view Key, Json& InOutValue);  // any value, unchecked

    template <typename EnumType>
        requires std::is_enum_v<EnumType>
    void Read(std::string_view Key, EnumType& InOutValue) {
        if (const std::string* Name = TakeString(Key)) {
            if (const std::optional<EnumType> Parsed = EnumFromName<EnumType>(*Name)) {
                InOutValue = *Parsed;
            } else {
                FailUnknownName(Key, *Name, EnumNameList<EnumType>());
            }
        }
    }

    template <AssetPathKind Kind>
    void Read(std::string_view Key, AssetPath<Kind>& InOutValue) {
        if (const std::string* Text = TakeString(Key)) {
            if (Text->empty()) {
                Fail(Key, std::format("expected {} path", DescribeAssetPathKind(Kind)));
                return;
            }
            if (const Result<void> Checked = CheckAssetPathForm(Kind, *Text); !Checked) {
                Fail(Key, Checked.error().Message);
                return;
            }
            InOutValue = AssetPath<Kind>::FromData(*Text);
        }
    }

    template <AssetPathKind Kind>
    void Read(std::string_view Key, std::vector<AssetPath<Kind>>& InOutValue) {
        std::vector<std::string> Texts;
        Read(Key, Texts);
        std::vector<AssetPath<Kind>> Parsed;
        Parsed.reserve(Texts.size());
        for (const std::string& Text : Texts) {
            if (const Result<void> Checked = CheckAssetPathForm(Kind, Text); !Checked) {
                Fail(Key, Checked.error().Message);
                return;
            }
            Parsed.push_back(AssetPath<Kind>::FromData(Text));
        }
        if (Has(Key) && !HasError()) {
            InOutValue = std::move(Parsed);
        }
    }

    template <typename ValueType>
    void Read(std::string_view Key, std::optional<ValueType>& OutValue) {
        if (Object[Key].IsNull()) {
            ReadKeys.emplace_back(Key);
        } else {
            ValueType Parsed{};
            const bool HadError = HasError();
            Read(Key, Parsed);
            if (!HadError && !HasError()) {
                OutValue = std::move(Parsed);
            }
        }
    }

    template <typename ParseFunction>
    void ReadObject(std::string_view Key, ParseFunction&& Parse) {
        if (const Json* Value = TakeObject(Key)) {
            JsonObjectReader Child(*Value, ChildPath(Key), Unknown);
            std::forward<ParseFunction>(Parse)(Child);
            Absorb(Child);
        }
    }

    template <typename ElementType, typename ParseFunction>
    void ReadArray(std::string_view Key, std::vector<ElementType>& InOutValue, ParseFunction&& Parse) {
        if (const Json* Value = TakeArray(Key)) {
            std::vector<ElementType> Parsed;
            Parsed.reserve(Value->Size());
            for (const Json& Element : Value->Elements()) {
                JsonObjectReader Item(Element, ElementPath(Key, Parsed.size()), Unknown);
                Parse(Item, Parsed.emplace_back());
                Absorb(Item);
                if (HasError()) {
                    return;
                }
            }
            InOutValue = std::move(Parsed);
        }
    }

    [[nodiscard]] bool Has(std::string_view Key) const;

    [[nodiscard]] std::vector<std::string> Keys() const;

    // Reads as the function without "Required" does, and fails when the key is missing.
    template <typename ValueType>
    void ReadRequired(std::string_view Key, ValueType& OutValue) {
        FailIfMissing(Key);
        Read(Key, OutValue);
    }
    template <typename ParseFunction>
    void ReadRequiredObject(std::string_view Key, ParseFunction&& Parse) {
        FailIfMissing(Key);
        ReadObject(Key, std::forward<ParseFunction>(Parse));
    }
    template <typename ElementType, typename ParseFunction>
    void ReadRequiredArray(std::string_view Key, std::vector<ElementType>& OutValue, ParseFunction&& Parse) {
        FailIfMissing(Key);
        ReadArray(Key, OutValue, std::forward<ParseFunction>(Parse));
    }

    [[nodiscard]] const Json* Find(std::string_view Key);

    // Accepts a key that is read somewhere else, so Finish does not report it as unknown.
    void Skip(std::string_view Key);

    void Fail(std::string_view Key, std::string_view Message);

    [[nodiscard]] std::string ChildPath(std::string_view Key) const;
    [[nodiscard]] std::string ElementPath(std::string_view Key, usize Index) const;

    [[nodiscard]] bool HasError() const noexcept {
        return !Error.empty();
    }

    [[nodiscard]] Result<void> Finish();

private:
    [[nodiscard]] const Json* Take(std::string_view Key);
    [[nodiscard]] const std::string* TakeString(std::string_view Key);
    [[nodiscard]] const Json* TakeObject(std::string_view Key);
    [[nodiscard]] const Json* TakeArray(std::string_view Key);
    void Absorb(JsonObjectReader& Child);
    void FailIfMissing(std::string_view Key) {
        if (!Has(Key)) {
            Fail(Key, "is required");
        }
    }
    void FailUnknownName(std::string_view Key, std::string_view Name, std::span<const std::string_view> Known);

    template <typename EnumType>
    [[nodiscard]] static std::vector<std::string_view> EnumNameList() {
        std::vector<std::string_view> Names;
        Names.reserve(EnumValues<EnumType>.size());
        for (const EnumType Value : EnumValues<EnumType>) {
            Names.push_back(EnumName(Value));
        }
        return Names;
    }

    const Json& Object;
    std::string Path;
    UnknownKeys Unknown = UnknownKeys::Reject;
    std::vector<std::string> ReadKeys;
    std::string Error;
};

}  // namespace plana::core
