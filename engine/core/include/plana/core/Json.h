#pragma once
// The engine's JSON value: null, bool, integer, number, string, array or object. Building:
//
//   core::Json Entry{{"name", "Chisa"}, {"scale", 1.5}, {"tags", core::Json::MakeArray({"hero", "npc"})}};
//   Entry["hidden"] = true;                 // writing a key of a null value makes it an object
//   Entry["path"].PushBack(Vec3Json);        // pushing onto a null value makes it an array
//
// Reading never throws, never asserts and never inserts. Every reader checks the type and gives nullptr or
// std::nullopt otherwise:
//
//   if (const Json* Scale = Entry.Find("scale")) { if (const std::optional<f32> Value = Scale->AsF32()) { ... } }
//   for (const auto& [Key, Value] : Entry.Members()) { ... }      // sorted by key (byte order)
//
// References and pointers to members and elements stay valid while other members are added or removed (objects
// are a std::map); adding or removing array elements moves the elements after it.
//   for (const Json& Element : Entry.Elements()) { ... }
//
// Files in the engine's own formats are read with core::JsonObjectReader, which reports unknown keys and wrong types
// with a path; the readers here are for code that walks values whose shape it does not know (schema checks, edit
// histories, inspectors). Text: Json::Parse, core::ToCanonicalJsonText / ToCompactJsonText (CanonicalJson.h).
#include <array>
#include <concepts>
#include <cstddef>
#include <functional>
#include <initializer_list>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>
#include <vector>

#include "plana/core/Types.h"

namespace plana::core {

class JsonListItem;

class Json final {
public:
    using MemberMap = std::map<std::string, Json, std::less<>>;

    enum class Kind : u8 {
        Null,
        Bool,
        Integer,
        Unsigned,
        Number,
        String,
        Array,
        Object,
    };

    Json() noexcept;
    Json(const Json& Other);
    Json(Json&& Other) noexcept;
    Json& operator=(const Json& Other);
    Json& operator=(Json&& Other) noexcept;
    ~Json();
    // Json values convert implicitly from JSON primitives and containers (object/array literals and FieldCodec).
    // NOLINTBEGIN(google-explicit-constructor)
    Json(std::nullptr_t) noexcept;
    Json(bool Value) noexcept;
    template <typename IntegerType>
        requires(std::is_integral_v<IntegerType> && !std::is_same_v<IntegerType, bool>)
    Json(IntegerType Number) noexcept;
    template <std::floating_point FloatType>
    Json(FloatType Number) noexcept;
    Json(const char* Text);
    Json(std::string Text) noexcept;
    Json(std::string_view Text);
    template <typename ElementType>
        requires std::is_constructible_v<Json, const ElementType&>
    Json(const std::vector<ElementType>& Elements);
    template <typename ElementType, usize Count>
        requires std::is_constructible_v<Json, const ElementType&>
    Json(const std::array<ElementType, Count>& Elements);
    // NOLINTEND(google-explicit-constructor)
    Json(std::initializer_list<JsonListItem> Items);

    [[nodiscard]] static Json MakeArray(std::initializer_list<Json> Elements = {});
    [[nodiscard]] static Json MakeObject();

    [[nodiscard]] static std::optional<Json> Parse(std::string_view Text, std::string* OutError = nullptr);

    [[nodiscard]] Kind GetKind() const noexcept {
        return static_cast<Kind>(Storage.index());
    }
    [[nodiscard]] bool IsNull() const noexcept {
        return GetKind() == Kind::Null;
    }
    [[nodiscard]] bool IsBool() const noexcept {
        return GetKind() == Kind::Bool;
    }
    [[nodiscard]] bool IsInteger() const noexcept {
        return GetKind() == Kind::Integer || GetKind() == Kind::Unsigned;
    }
    [[nodiscard]] bool IsNumber() const noexcept {
        return IsInteger() || GetKind() == Kind::Number;
    }
    [[nodiscard]] bool IsString() const noexcept {
        return GetKind() == Kind::String;
    }
    [[nodiscard]] bool IsArray() const noexcept {
        return GetKind() == Kind::Array;
    }
    [[nodiscard]] bool IsObject() const noexcept {
        return GetKind() == Kind::Object;
    }

    [[nodiscard]] std::optional<bool> AsBool() const noexcept;
    [[nodiscard]] std::optional<f64> AsF64() const noexcept;
    [[nodiscard]] std::optional<f32> AsF32() const noexcept;
    [[nodiscard]] std::optional<i64> AsI64() const noexcept;
    [[nodiscard]] std::optional<i32> AsI32() const noexcept;
    [[nodiscard]] std::optional<u64> AsU64() const noexcept;
    [[nodiscard]] std::optional<u32> AsU32() const noexcept;
    [[nodiscard]] const std::string* AsString() const noexcept;

    [[nodiscard]] const Json* Find(std::string_view Key) const noexcept;
    [[nodiscard]] Json* Find(std::string_view Key) noexcept;
    [[nodiscard]] bool Contains(std::string_view Key) const noexcept {
        return Find(Key) != nullptr;
    }
    [[nodiscard]] const Json* Element(usize Index) const noexcept;
    [[nodiscard]] Json* Element(usize Index) noexcept;
    [[nodiscard]] std::span<const Json> Elements() const& noexcept;
    [[nodiscard]] std::span<Json> Elements() & noexcept;
    void Elements() const&& = delete;
    [[nodiscard]] const MemberMap& Members() const& noexcept;
    void Members() const&& = delete;
    [[nodiscard]] usize Size() const noexcept;
    [[nodiscard]] bool IsEmpty() const noexcept;
    [[nodiscard]] std::string StringOr(std::string_view Key, std::string_view DefaultValue = {}) const;

    // The member Key, inserted as null when missing. A null value becomes an empty object first; any other
    // non-object value is replaced by an empty object (an assert in debug builds: writing a key into a number or
    // array is a bug).
    Json& operator[](std::string_view Key);
    [[nodiscard]] const Json& operator[](std::string_view Key) const noexcept;
    [[nodiscard]] const Json& operator[](usize Index) const noexcept;
    Json& operator[](usize Index);
    void PushBack(Json Element);
    [[nodiscard]] bool Erase(std::string_view Key);
    [[nodiscard]] bool EraseElement(usize Index);
    void MergePatch(const Json& Patch);

    [[nodiscard]] bool operator==(const Json& Other) const;

private:
    using ArrayStorage = std::vector<Json>;
    using ObjectStorage = MemberMap;

    [[nodiscard]] ObjectStorage& EnsureObject();
    [[nodiscard]] ArrayStorage& EnsureArray();

    std::variant<std::monostate, bool, i64, u64, f64, std::string, ArrayStorage, ObjectStorage> Storage;
};

using JsonMember = Json::MemberMap::value_type;

class JsonListItem final {
public:
    template <typename ValueType>
        requires std::is_constructible_v<Json, ValueType&&>
    // NOLINTNEXTLINE(google-explicit-constructor): accepts any Json-convertible element inside initializer lists
    JsonListItem(ValueType&& InValue)
        : Value(std::forward<ValueType>(InValue)) {}
    JsonListItem(std::initializer_list<JsonListItem> Items)
        : Value(Items) {}

    Json Value;
};

inline Json::Json() noexcept = default;
inline Json::Json(const Json& Other) = default;
inline Json::Json(Json&& Other) noexcept = default;
inline Json& Json::operator=(const Json& Other) = default;
inline Json& Json::operator=(Json&& Other) noexcept = default;
inline Json::~Json() = default;
inline Json::Json(std::nullptr_t) noexcept {}
inline Json::Json(bool Value) noexcept
    : Storage(Value) {}
inline Json::Json(const char* Text)
    : Storage(std::string(Text)) {}
inline Json::Json(std::string Text) noexcept
    : Storage(std::move(Text)) {}
inline Json::Json(std::string_view Text)
    : Storage(std::string(Text)) {}
template <typename IntegerType>
    requires(std::is_integral_v<IntegerType> && !std::is_same_v<IntegerType, bool>)
Json::Json(IntegerType Number) noexcept
    : Storage(static_cast<std::conditional_t<std::is_signed_v<IntegerType>, i64, u64>>(Number)) {}
template <std::floating_point FloatType>
Json::Json(FloatType Number) noexcept
    : Storage(static_cast<f64>(Number)) {}
template <typename ElementType>
    requires std::is_constructible_v<Json, const ElementType&>
Json::Json(const std::vector<ElementType>& Elements)
    : Storage(ArrayStorage(Elements.begin(), Elements.end())) {}
template <typename ElementType, usize Count>
    requires std::is_constructible_v<Json, const ElementType&>
Json::Json(const std::array<ElementType, Count>& Elements)
    : Storage(ArrayStorage(Elements.begin(), Elements.end())) {}

}  // namespace plana::core
