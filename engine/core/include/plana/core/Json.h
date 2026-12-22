#pragma once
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
    // An f32 is held as the number its shortest text names (0.01f as 0.01), the same as when that text is read from a
    // file. A plain cast would hold 0.00999999977, which a limit of 0.01 refuses.
    [[nodiscard]] static f64 WidenByDecimal(f32 Number) noexcept;
    [[nodiscard]] static f64 WidenByDecimal(f64 Number) noexcept {
        return Number;
    }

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
    : Storage(WidenByDecimal(Number)) {}
template <typename ElementType>
    requires std::is_constructible_v<Json, const ElementType&>
Json::Json(const std::vector<ElementType>& Elements)
    : Storage(ArrayStorage(Elements.begin(), Elements.end())) {}
template <typename ElementType, usize Count>
    requires std::is_constructible_v<Json, const ElementType&>
Json::Json(const std::array<ElementType, Count>& Elements)
    : Storage(ArrayStorage(Elements.begin(), Elements.end())) {}

}  // namespace plana::core
