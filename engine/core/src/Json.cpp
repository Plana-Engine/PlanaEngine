#include "plana/core/Json.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <format>
#include <limits>
#include <nlohmann/json.hpp>
#include <system_error>
#include <utility>

#include "plana/core/Assert.h"

namespace plana::core {

namespace {

template <typename IntegerType>
[[nodiscard]] std::optional<IntegerType> IntegerIn(i64 Value) noexcept {
    if (std::in_range<IntegerType>(Value)) {
        return static_cast<IntegerType>(Value);
    }
    return std::nullopt;
}

template <typename IntegerType>
[[nodiscard]] std::optional<IntegerType> IntegerIn(u64 Value) noexcept {
    if (std::in_range<IntegerType>(Value)) {
        return static_cast<IntegerType>(Value);
    }
    return std::nullopt;
}

class JsonSaxBuilder final {
public:
    explicit JsonSaxBuilder(std::string_view ParsedText) noexcept
        : Text(ParsedText) {}

    // NOLINTBEGIN(readability-identifier-naming)
    bool null() {
        return Add(Json{});
    }
    bool boolean(bool Value) {
        return Add(Json(Value));
    }
    bool number_integer(i64 Value) {
        return Add(Json(Value));
    }
    bool number_unsigned(u64 Value) {
        return Add(Json(Value));
    }
    bool number_float(f64 Value, const std::string&) {
        return Add(Json(Value));
    }
    bool string(std::string& Value) {
        return Add(Json(std::move(Value)));
    }
    bool binary(std::vector<u8>&) {
        Error = "binary values are not JSON text";
        return false;
    }
    bool start_object(usize) {
        return Open(Json::MakeObject());
    }
    bool key(std::string& Key) {
        Stack.back().PendingKey = std::move(Key);
        return true;
    }
    bool end_object() {
        return Close();
    }
    bool start_array(usize) {
        return Open(Json::MakeArray());
    }
    bool end_array() {
        return Close();
    }
    // what() of the exception is already freed text on MSVC with _HAS_EXCEPTIONS=0.
    bool parse_error(usize CharactersRead, const std::string& LastToken, const nlohmann::detail::exception&) {
        const std::string_view Before = Text.substr(0, CharactersRead - 1);
        const usize LineBegin = Before.rfind('\n') + 1;
        Error = std::format(
            "parse error at line {}, column {} near '{}'",
            std::ranges::count(Before, '\n') + 1,
            Before.size() - LineBegin + 1,
            LastToken
        );
        return false;
    }

    // NOLINTEND(readability-identifier-naming)

    [[nodiscard]] Json TakeResult() {
        return std::move(Result);
    }
    [[nodiscard]] const std::string& GetError() const noexcept {
        return Error;
    }

private:
    struct Frame {
        Json Container;
        std::string PendingKey;
    };

    // Whatever visits a Json calls itself for each level, so a file of nothing but brackets would use up the stack.
    static constexpr usize DeepestLevel = 256;

    bool Open(Json Container) {
        if (Stack.size() == DeepestLevel) {
            Error = std::format("arrays and objects are nested more than {} levels deep", DeepestLevel);
            return false;
        }
        Stack.push_back(Frame{.Container = std::move(Container), .PendingKey = {}});
        return true;
    }

    bool Add(Json Value) {
        if (Stack.empty()) {
            Result = std::move(Value);
        } else if (Stack.back().Container.IsObject()) {
            Stack.back().Container[Stack.back().PendingKey] = std::move(Value);
        } else {
            Stack.back().Container.PushBack(std::move(Value));
        }
        return true;
    }

    bool Close() {
        Json Finished = std::move(Stack.back().Container);
        Stack.pop_back();
        return Add(std::move(Finished));
    }

    std::string_view Text;
    std::vector<Frame> Stack;
    Json Result;
    std::string Error;
};

[[nodiscard]] bool NumbersEqual(const Json& Lhs, const Json& Rhs) {
    if (Lhs.IsInteger() && Rhs.IsInteger()) {
        if (const std::optional<i64> Left = Lhs.AsI64()) {
            return Rhs.AsI64() == Left;
        }
        return Lhs.AsU64() == Rhs.AsU64();
    }
    const auto ToF64 = [](const Json& Value) -> f64 {
        if (const std::optional<i64> Signed = Value.AsI64()) {
            return static_cast<f64>(*Signed);
        }
        if (const std::optional<u64> Unsigned = Value.AsU64()) {
            return static_cast<f64>(*Unsigned);
        }
        return Value.AsF64().value_or(std::numeric_limits<f64>::quiet_NaN());
    };
    return ToF64(Lhs) == ToF64(Rhs);
}

}  // namespace

f64 Json::WidenByDecimal(f32 Number) noexcept {
    std::array<char, 32> Buffer{};
    const std::to_chars_result Written = std::to_chars(Buffer.data(), Buffer.data() + Buffer.size(), Number);
    f64 Widened = 0.0;
    const f64 Largest = static_cast<f64>(std::numeric_limits<f32>::max());
    if (!std::isfinite(Number) || Written.ec != std::errc{} ||
        std::from_chars(Buffer.data(), Written.ptr, Widened).ec != std::errc{} || std::abs(Widened) > Largest ||
        static_cast<f32>(Widened) != Number) {
        return static_cast<f64>(Number);
    }
    return Widened;
}

Json::Json(std::initializer_list<JsonListItem> Items) {
    const bool LooksLikeObject = std::ranges::all_of(Items, [](const JsonListItem& Item) {
        return Item.Value.IsArray() && Item.Value.Size() == 2 && Item.Value.Elements()[0].IsString();
    });
    if (LooksLikeObject && Items.size() > 0) {
        Storage = ObjectStorage{};
        for (const JsonListItem& Item : Items) {
            (*this)[*Item.Value.Elements()[0].AsString()] = Item.Value.Elements()[1];
        }
        return;
    }
    ArrayStorage Array;
    Array.reserve(Items.size());
    for (const JsonListItem& Item : Items) {
        Array.push_back(Item.Value);
    }
    Storage = std::move(Array);
}

Json Json::MakeArray(std::initializer_list<Json> Elements) {
    Json Result;
    Result.Storage = ArrayStorage(Elements.begin(), Elements.end());
    return Result;
}

Json Json::MakeObject() {
    Json Result;
    Result.Storage = ObjectStorage{};
    return Result;
}

Result<Json> Json::Parse(std::string_view Text) {
    JsonSaxBuilder Builder(Text);
    if (!nlohmann::json::sax_parse(Text, &Builder, nlohmann::json::input_format_t::json, true, true)) {
        return Fail(ErrorCode::InvalidData, Builder.GetError());
    }
    return Builder.TakeResult();
}

std::optional<bool> Json::AsBool() const noexcept {
    if (const bool* Flag = std::get_if<bool>(&Storage)) {
        return *Flag;
    }
    return std::nullopt;
}

std::optional<f64> Json::AsF64() const noexcept {
    if (const f64* Number = std::get_if<f64>(&Storage)) {
        return std::isfinite(*Number) ? std::optional<f64>(*Number) : std::nullopt;
    }
    if (const i64* Signed = std::get_if<i64>(&Storage)) {
        return static_cast<f64>(*Signed);
    }
    if (const u64* Unsigned = std::get_if<u64>(&Storage)) {
        return static_cast<f64>(*Unsigned);
    }
    return std::nullopt;
}

std::optional<f32> Json::AsF32() const noexcept {
    const std::optional<f64> Number = AsF64();
    if (!Number || std::abs(*Number) > static_cast<f64>(std::numeric_limits<f32>::max())) {
        return std::nullopt;
    }
    return static_cast<f32>(*Number);
}

std::optional<i64> Json::AsI64() const noexcept {
    if (const i64* Signed = std::get_if<i64>(&Storage)) {
        return *Signed;
    }
    if (const u64* Unsigned = std::get_if<u64>(&Storage)) {
        return IntegerIn<i64>(*Unsigned);
    }
    return std::nullopt;
}

std::optional<i32> Json::AsI32() const noexcept {
    const std::optional<i64> Number = AsI64();
    return Number ? IntegerIn<i32>(*Number) : std::nullopt;
}

std::optional<u64> Json::AsU64() const noexcept {
    if (const u64* Unsigned = std::get_if<u64>(&Storage)) {
        return *Unsigned;
    }
    if (const i64* Signed = std::get_if<i64>(&Storage)) {
        return IntegerIn<u64>(*Signed);
    }
    return std::nullopt;
}

std::optional<u32> Json::AsU32() const noexcept {
    const std::optional<u64> Number = AsU64();
    return Number ? IntegerIn<u32>(*Number) : std::nullopt;
}

const std::string* Json::AsString() const noexcept {
    return std::get_if<std::string>(&Storage);
}

const Json* Json::Find(std::string_view Key) const noexcept {
    const auto* Object = std::get_if<ObjectStorage>(&Storage);
    if (Object == nullptr) {
        return nullptr;
    }
    const auto Found = Object->find(Key);
    return Found != Object->end() ? &Found->second : nullptr;
}

Json* Json::Find(std::string_view Key) noexcept {
    auto* Object = std::get_if<ObjectStorage>(&Storage);
    if (Object == nullptr) {
        return nullptr;
    }
    const auto Found = Object->find(Key);
    return Found != Object->end() ? &Found->second : nullptr;
}

const Json* Json::Element(usize Index) const noexcept {
    const std::span<const Json> All = Elements();
    return Index < All.size() ? &All[Index] : nullptr;
}

Json* Json::Element(usize Index) noexcept {
    auto* Array = std::get_if<ArrayStorage>(&Storage);
    return (Array != nullptr && Index < Array->size()) ? &(*Array)[Index] : nullptr;
}

void Json::EraseElement(usize Index) {
    if (auto* Array = std::get_if<ArrayStorage>(&Storage); Array != nullptr && Index < Array->size()) {
        Array->erase(Array->begin() + static_cast<std::ptrdiff_t>(Index));
    }
}

std::span<const Json> Json::Elements() const& noexcept {
    if (const ArrayStorage* Array = std::get_if<ArrayStorage>(&Storage)) {
        return *Array;
    }
    return {};
}

std::span<Json> Json::Elements() & noexcept {
    if (auto* Array = std::get_if<ArrayStorage>(&Storage)) {
        return *Array;
    }
    return {};
}

const Json::MemberMap& Json::Members() const& noexcept {
    static const MemberMap NoMembers;
    const auto* Object = std::get_if<ObjectStorage>(&Storage);
    return Object != nullptr ? *Object : NoMembers;
}

usize Json::Size() const noexcept {
    return Elements().size() + Members().size();
}

const Json& Json::operator[](std::string_view Key) const noexcept {
    static const Json Missing;
    const Json* Value = Find(Key);
    return Value != nullptr ? *Value : Missing;
}

const Json& Json::operator[](usize Index) const noexcept {
    static const Json Missing;
    const Json* Value = Element(Index);
    return Value != nullptr ? *Value : Missing;
}

Json& Json::operator[](usize Index) {
    ArrayStorage& Array = EnsureArray();
    if (Index >= Array.size()) {
        Array.resize(Index + 1);
    }
    return Array[Index];
}

std::string Json::StringOr(std::string_view Key, std::string_view DefaultValue) const {
    if (const Json* Value = Find(Key)) {
        if (const std::string* Text = Value->AsString()) {
            return *Text;
        }
    }
    return std::string(DefaultValue);
}

bool Json::IsEmpty() const noexcept {
    if (const std::string* Text = AsString()) {
        return Text->empty();
    }
    return IsNull() || ((IsArray() || IsObject()) && Size() == 0);
}

Json::ObjectStorage& Json::EnsureObject() {
    if (!IsObject()) {
        PLANA_ASSERT(IsNull(), "writing a key into a JSON value that is not an object");
        Storage = ObjectStorage{};
    }
    return std::get<ObjectStorage>(Storage);
}

Json::ArrayStorage& Json::EnsureArray() {
    if (!IsArray()) {
        PLANA_ASSERT(IsNull(), "pushing onto a JSON value that is not an array");
        Storage = ArrayStorage{};
    }
    return std::get<ArrayStorage>(Storage);
}

Json& Json::operator[](std::string_view Key) {
    ObjectStorage& Object = EnsureObject();
    const auto Found = Object.find(Key);
    if (Found != Object.end()) {
        return Found->second;
    }
    return Object.emplace(std::string(Key), Json{}).first->second;
}

void Json::PushBack(Json Element) {
    EnsureArray().push_back(std::move(Element));
}

void Json::Erase(std::string_view Key) {
    if (auto* Object = std::get_if<ObjectStorage>(&Storage)) {
        if (const auto Found = Object->find(Key); Found != Object->end()) {
            Object->erase(Found);
        }
    }
}

void Json::MergePatch(const Json& Patch) {
    if (!Patch.IsObject()) {
        *this = Patch;
        return;
    }
    if (!IsObject()) {
        Storage = ObjectStorage{};
    }
    for (const auto& [Key, PatchValue] : Patch.Members()) {
        if (PatchValue.IsNull()) {
            Erase(Key);
        } else {
            (*this)[Key].MergePatch(PatchValue);
        }
    }
}

bool Json::operator==(const Json& Other) const {
    if (IsNumber() && Other.IsNumber()) {
        return NumbersEqual(*this, Other);
    }
    if (GetKind() != Other.GetKind()) {
        return false;
    }
    switch (GetKind()) {
        case Kind::Null:
            return true;
        case Kind::Bool:
            return AsBool() == Other.AsBool();
        case Kind::Integer:
        case Kind::Unsigned:
        case Kind::Number:
            return NumbersEqual(*this, Other);
        case Kind::String:
            return *AsString() == *Other.AsString();
        case Kind::Array:
            return std::ranges::equal(Elements(), Other.Elements());
        case Kind::Object:
            return std::ranges::equal(Members(), Other.Members());
    }
    return false;
}

}  // namespace plana::core
