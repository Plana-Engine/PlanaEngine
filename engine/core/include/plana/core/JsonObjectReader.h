#pragma once

// Reader for JSON objects: a value of the wrong type, a non-finite number or an out-of-range integer is an error, and
// in the default UnknownKeys::Reject mode so is every key the parser does not read. A missing key keeps the value the
// caller passed in (its default). Foreign formats (glTF, VRM extensions, external protocols) pass UnknownKeys::Allow.
// The first error wins and carries the full path ("graph.states[2].clip: must be a string").
//
//   core::JsonObjectReader Reader(Object, "turn_around");
//   Reader.Read("duration_sec", Parsed.DurationSec);
//   Reader.Read("mode", Parsed.Mode);                                     // enum by enumerator name
//   Reader.ReadObject("blend", [&](core::JsonObjectReader& Blend) { Blend.Read("half_life_sec", Parsed.HalfLife); });
//   Reader.ReadArray("samples", Parsed.Samples, [](core::JsonObjectReader& Item, Sample& Out) {
//       Item.ReadRequired("clip", Out.Clip);
//   });
//   if (!Reader.Finish(OutError)) { return false; }   // "turn_around: unknown key 'duraton_sec' (known: ...)"

#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::core {

class JsonObjectReader final {
public:
    // Reject: Finish fails on a key nothing read (the engine's own formats). Allow: other keys are ignored (foreign
    // formats that add fields we do not use).
    enum class UnknownKeys : u8 {
        Reject,
        Allow,
    };

    // Path names the object in error messages ("profiles.default.states.jump").
    JsonObjectReader(const Json& InObject, std::string InPath, UnknownKeys InUnknownKeys = UnknownKeys::Reject);
    // The reader keeps a reference to the object: a temporary would dangle.
    JsonObjectReader(Json&& InObject, std::string InPath, UnknownKeys InUnknownKeys = UnknownKeys::Reject) = delete;
    // Transitional while modules move off nlohmann: reads a converted copy of InObject.
    JsonObjectReader(
        const nlohmann::json& InObject,
        std::string InPath,
        UnknownKeys InUnknownKeys = UnknownKeys::Reject
    );

    void Read(std::string_view Key, bool& InOutValue);
    void Read(std::string_view Key, f32& InOutValue);
    void Read(std::string_view Key, f64& InOutValue);
    void Read(std::string_view Key, i32& InOutValue);
    void Read(std::string_view Key, i64& InOutValue);
    void Read(std::string_view Key, u32& InOutValue);
    void Read(std::string_view Key, u64& InOutValue);
    void Read(std::string_view Key, std::string& InOutValue);
    void Read(std::string_view Key, Vec2& InOutValue);
    void Read(std::string_view Key, Vec3& InOutValue);
    void Read(std::string_view Key, Vec4& InOutValue);
    // Arrays of one scalar type; any element of another type fails the whole key and leaves InOutValue unchanged.
    void Read(std::string_view Key, std::vector<std::string>& InOutValue);
    void Read(std::string_view Key, std::vector<f32>& InOutValue);
    void Read(std::string_view Key, std::vector<i32>& InOutValue);
    void Read(std::string_view Key, std::vector<u32>& InOutValue);

    // An enum by its enumerator name (core::EnumFromName: exact, case-sensitive, never "Count").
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

    // Sets OutValue only when Key is present, so "absent" and "present with the default value" stay apart.
    template <typename ValueType>
    void Read(std::string_view Key, std::optional<ValueType>& OutValue) {
        if (Has(Key)) {
            ValueType Parsed{};
            const bool HadError = HasError();
            Read(Key, Parsed);
            if (!HadError && !HasError()) {
                OutValue = std::move(Parsed);
            }
        }
    }

    // The nested object Key, read by Parse(JsonObjectReader& Child) with the same UnknownKeys mode; nothing happens
    // when Key is absent. The child's errors become this reader's.
    template <typename ParseFunction>
    void ReadObject(std::string_view Key, ParseFunction&& Parse) {
        if (const Json* Value = TakeObject(Key)) {
            JsonObjectReader Child(*Value, ChildPath(Key), Unknown);
            std::forward<ParseFunction>(Parse)(Child);
            Absorb(Child);
        }
    }

    // The array of objects Key, each read into a new ElementType by Parse(JsonObjectReader& Item, ElementType& Out).
    // InOutValue is replaced only when every element parsed.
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

    // A copy of Key's value as it is, for data kept and written back without being understood (scene fields of
    // unknown components, extension blocks). Absent keys leave OutValue unchanged.
    void ReadRaw(std::string_view Key, Json& OutValue);
    // Transitional while modules move off nlohmann.
    void ReadRaw(std::string_view Key, nlohmann::json& OutValue);

    // True when the object holds Key (does not mark it as read).
    [[nodiscard]] bool Has(std::string_view Key) const;

    // Every key of the object (sorted), for objects used as maps ("target_weights": {"3": 0.5}). Read each with
    // Read(Key, ...); nothing is marked as read here.
    [[nodiscard]] std::vector<std::string> Keys() const;

    // Like Read, but a missing key is an error.
    template <typename ValueType>
    void ReadRequired(std::string_view Key, ValueType& OutValue) {
        if (!Has(Key)) {
            Fail(Key, "is required");
            return;
        }
        Read(Key, OutValue);
    }

    // The raw value of Key for nested parsing (marked as read), or null when the key is absent.
    [[nodiscard]] const Json* Find(std::string_view Key);

    // Records an error for Key (the first error wins); use it for checks the typed Read calls cannot express.
    void Fail(std::string_view Key, std::string_view Message);

    [[nodiscard]] std::string ChildPath(std::string_view Key) const;
    [[nodiscard]] std::string ElementPath(std::string_view Key, usize Index) const;

    [[nodiscard]] bool HasError() const noexcept {
        return !Error.empty();
    }

    // False with OutError set when any read failed or the object holds a key nothing read.
    [[nodiscard]] bool Finish(std::string& OutError);

private:
    [[nodiscard]] const Json* Take(std::string_view Key);
    [[nodiscard]] const std::string* TakeString(std::string_view Key);
    [[nodiscard]] const Json* TakeObject(std::string_view Key);
    [[nodiscard]] const Json* TakeArray(std::string_view Key);
    // Copies Child's first error (unknown keys included) into this reader.
    void Absorb(JsonObjectReader& Child);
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

    JsonObjectReader(std::shared_ptr<const Json> InOwned, std::string InPath, UnknownKeys InUnknownKeys);

    // Holds the converted copy for the transitional nlohmann constructor; null otherwise.
    std::shared_ptr<const Json> Owned;
    const Json& Object;
    std::string Path;
    UnknownKeys Unknown = UnknownKeys::Reject;
    std::vector<std::string> ReadKeys;
    std::string Error;
};

}  // namespace plana::core
