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
    // An object's members, sorted by key (byte order).
    using MemberMap = std::map<std::string, Json, std::less<>>;

    enum class Kind : u8 {
        Null,
        Bool,
        // Integer holds an i64 and Unsigned a u64; parsed text gives Unsigned for every integer >= 0. Read either with
        // AsI64 / AsU64 / AsI32 / AsU32, which check the range.
        Integer,
        Unsigned,
        Number,
        String,
        Array,
        Object,
    };

    // Constructors and special members are defined below the class: the storage needs Json complete.
    Json() noexcept;
    Json(const Json& Other);
    Json(Json&& Other) noexcept;
    Json& operator=(const Json& Other);
    Json& operator=(Json&& Other) noexcept;
    ~Json();
    // Implicit on purpose, so values and braced lists build a Json directly.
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
    // An object when every item is a two-element array starting with a string ({{"key", value}, ...}), otherwise an
    // array. Json{} is null. Inside a braced list, {X} is always a one-element array, also when X is a Json (the items
    // are JsonListItem, so no compiler treats {X} as a copy of X). A whole value braced from one Json (Json V{X}, or
    // {X} passed as a Json argument) still differs by compiler: copy with Json(X), wrap with MakeArray({X}). Use
    // MakeArray / MakeObject when the shape must not depend on the items.
    Json(std::initializer_list<JsonListItem> Items);

    [[nodiscard]] static Json MakeArray(std::initializer_list<Json> Elements = {});
    [[nodiscard]] static Json MakeObject();

    // Text to a value; std::nullopt (and OutError when given) for text that is not one complete JSON value.
    // // and /* */ comments are allowed (content files use them).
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
    // Any integer or floating-point number.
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

    // Value readers: the value when this holds that type, otherwise std::nullopt.
    [[nodiscard]] std::optional<bool> AsBool() const noexcept;
    // Any finite number.
    [[nodiscard]] std::optional<f64> AsF64() const noexcept;
    // Any number that stays finite as f32.
    [[nodiscard]] std::optional<f32> AsF32() const noexcept;
    // Integers only (1.0 is not an integer); values outside the target range give std::nullopt.
    [[nodiscard]] std::optional<i64> AsI64() const noexcept;
    [[nodiscard]] std::optional<i32> AsI32() const noexcept;
    [[nodiscard]] std::optional<u64> AsU64() const noexcept;
    [[nodiscard]] std::optional<u32> AsU32() const noexcept;
    // The string inside, or nullptr. Points into this value: keep it alive and unchanged while using the pointer.
    [[nodiscard]] const std::string* AsString() const noexcept;

    // The member Key of an object, or nullptr (also for non-objects).
    [[nodiscard]] const Json* Find(std::string_view Key) const noexcept;
    [[nodiscard]] Json* Find(std::string_view Key) noexcept;
    [[nodiscard]] bool Contains(std::string_view Key) const noexcept {
        return Find(Key) != nullptr;
    }
    // The element Index of an array, or nullptr (also for non-arrays).
    [[nodiscard]] const Json* Element(usize Index) const noexcept;
    [[nodiscard]] Json* Element(usize Index) noexcept;
    // The elements of an array; empty for any other value. Views into this value, so a temporary refuses them: a
    // range-for over Make().Elements() would read the temporary after it is destroyed; name the value first.
    [[nodiscard]] std::span<const Json> Elements() const& noexcept;
    [[nodiscard]] std::span<Json> Elements() & noexcept;
    void Elements() const&& = delete;
    // The members of an object, sorted by key; empty for any other value. Like Elements(), never of a temporary.
    [[nodiscard]] const MemberMap& Members() const& noexcept;
    void Members() const&& = delete;
    // Elements of an array or members of an object; 0 for any other value.
    [[nodiscard]] usize Size() const noexcept;
    // True for null, an empty array or an empty object, and also for an empty string.
    [[nodiscard]] bool IsEmpty() const noexcept;
    // The string member Key of an object, or DefaultValue when it is missing or not a string.
    [[nodiscard]] std::string StringOr(std::string_view Key, std::string_view DefaultValue = {}) const;

    // The member Key, inserted as null when missing. A null value becomes an empty object first; any other
    // non-object value is replaced by an empty object (an assert in debug builds: writing a key into a number or
    // array is a bug).
    Json& operator[](std::string_view Key);
    // The member Key of an object, or a null value when it is missing (also for non-objects).
    [[nodiscard]] const Json& operator[](std::string_view Key) const noexcept;
    // The element Index of an array, or a null value when it is out of range (also for non-arrays).
    [[nodiscard]] const Json& operator[](usize Index) const noexcept;
    // The element Index, growing the array with nulls when it is shorter. A null value becomes an empty array first;
    // any other non-array value is replaced by an empty array (an assert in debug builds).
    Json& operator[](usize Index);
    // Appends Element. A null value becomes an empty array first; any other non-array value is replaced by an empty
    // array (an assert in debug builds).
    void PushBack(Json Element);
    // Removes the member Key of an object; false when there was none.
    [[nodiscard]] bool Erase(std::string_view Key);
    // Removes the element Index of an array; false when there was none.
    [[nodiscard]] bool EraseElement(usize Index);
    // RFC 7386 merge patch: Patch's members replace or (when null) remove members here, recursively; a Patch that is
    // not an object replaces this value.
    void MergePatch(const Json& Patch);

    // Numbers compare by value across integer and floating kinds (1 == 1.0).
    [[nodiscard]] bool operator==(const Json& Other) const;

private:
    using ArrayStorage = std::vector<Json>;
    using ObjectStorage = MemberMap;

    [[nodiscard]] ObjectStorage& EnsureObject();
    [[nodiscard]] ArrayStorage& EnsureArray();

    // The index of each alternative is its Kind.
    std::variant<std::monostate, bool, i64, u64, f64, std::string, ArrayStorage, ObjectStorage> Storage;
};

// One member of an object: [Key, Value] in a structured binding.
using JsonMember = Json::MemberMap::value_type;

// One item of a braced Json list. A distinct type on purpose: list-initializing a Json from {X} where X is a Json
// copies X on some compilers and wraps it on others, but an item of another type is always wrapped.
class JsonListItem final {
public:
    // Implicit on purpose: the values of a braced list convert to items.
    template <typename ValueType>
        requires std::is_constructible_v<Json, ValueType&&>
    JsonListItem(ValueType&& InValue)
        : Value(std::forward<ValueType>(InValue)) {}
    // A nested braced list ({"key", value} or {1, 2}).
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
