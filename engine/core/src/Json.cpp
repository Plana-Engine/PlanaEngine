#include "plana/core/Json.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <limits>
#include <nlohmann/json.hpp>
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

// Lower bound of Key in members sorted by key.
[[nodiscard]] auto FindMemberSlot(std::span<JsonMember> Members, std::string_view Key) {
    return std::ranges::lower_bound(Members, Key, std::less<>{}, &JsonMember::Key);
}

[[nodiscard]] auto FindMemberSlot(std::span<const JsonMember> Members, std::string_view Key) {
    return std::ranges::lower_bound(Members, Key, std::less<>{}, &JsonMember::Key);
}

// Builds a Json from nlohmann's SAX events, so parsing needs no exceptions and keeps the error message.
class JsonBuilder final {
public:
    bool null() {  // NOLINT(readability-identifier-naming): nlohmann's SAX interface
        return Add(Json{});
    }
    bool boolean(bool Value) {  // NOLINT(readability-identifier-naming)
        return Add(Json(Value));
    }
    bool number_integer(i64 Value) {  // NOLINT(readability-identifier-naming)
        return Add(Json(Value));
    }
    bool number_unsigned(u64 Value) {  // NOLINT(readability-identifier-naming)
        return Add(Json(Value));
    }
    bool number_float(f64 Value, const std::string& /*Text*/) {  // NOLINT(readability-identifier-naming)
        return Add(Json(Value));
    }
    bool string(std::string& Value) {  // NOLINT(readability-identifier-naming)
        return Add(Json(std::move(Value)));
    }
    bool binary(std::vector<u8>& /*Value*/) {  // NOLINT(readability-identifier-naming)
        Error = "binary values are not JSON text";
        return false;
    }
    bool start_object(usize /*Count*/) {  // NOLINT(readability-identifier-naming)
        Stack.push_back(Frame{.Container = Json::MakeObject(), .PendingKey = {}});
        return true;
    }
    bool key(std::string& Key) {  // NOLINT(readability-identifier-naming)
        Stack.back().PendingKey = std::move(Key);
        return true;
    }
    bool end_object() {  // NOLINT(readability-identifier-naming)
        return Close();
    }
    bool start_array(usize /*Count*/) {  // NOLINT(readability-identifier-naming)
        Stack.push_back(Frame{.Container = Json::MakeArray(), .PendingKey = {}});
        return true;
    }
    bool end_array() {  // NOLINT(readability-identifier-naming)
        return Close();
    }
    bool parse_error(  // NOLINT(readability-identifier-naming)
        usize /*Position*/,
        const std::string& /*LastToken*/,
        const nlohmann::detail::exception& Failure
    ) {
        Error = Failure.what();
        return false;
    }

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

Json::Json(std::initializer_list<Json> Items) {
    const bool LooksLikeObject = std::ranges::all_of(Items, [](const Json& Item) {
        return Item.IsArray() && Item.Size() == 2 && Item.Elements()[0].IsString();
    });
    if (LooksLikeObject && Items.size() > 0) {
        Storage = ObjectStorage{};
        for (const Json& Item : Items) {
            (*this)[*Item.Elements()[0].AsString()] = Item.Elements()[1];
        }
        return;
    }
    Storage = ArrayStorage(Items.begin(), Items.end());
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

std::optional<Json> Json::Parse(std::string_view Text, std::string* OutError) {
    JsonBuilder Builder;
    const bool Parsed = nlohmann::json::sax_parse(Text, &Builder, nlohmann::json::input_format_t::json, true, true);
    if (!Parsed) {
        if (OutError != nullptr) {
            *OutError = Builder.GetError().empty() ? std::string("not valid JSON") : Builder.GetError();
        }
        return std::nullopt;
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
    const std::span<const JsonMember> Sorted = Members();
    const auto Slot = FindMemberSlot(Sorted, Key);
    return Slot != Sorted.end() && Slot->Key == Key ? &Slot->Value : nullptr;
}

Json* Json::Find(std::string_view Key) noexcept {
    const std::span<JsonMember> Sorted = Members();
    const auto Slot = FindMemberSlot(Sorted, Key);
    return Slot != Sorted.end() && Slot->Key == Key ? &Slot->Value : nullptr;
}

const Json* Json::Element(usize Index) const noexcept {
    const std::span<const Json> All = Elements();
    return Index < All.size() ? &All[Index] : nullptr;
}

Json* Json::Element(usize Index) noexcept {
    auto* Array = std::get_if<ArrayStorage>(&Storage);
    return (Array != nullptr && Index < Array->size()) ? &(*Array)[Index] : nullptr;
}

bool Json::EraseElement(usize Index) {
    auto* Array = std::get_if<ArrayStorage>(&Storage);
    if (Array == nullptr || Index >= Array->size()) {
        return false;
    }
    Array->erase(Array->begin() + static_cast<std::ptrdiff_t>(Index));
    return true;
}

std::span<const Json> Json::Elements() const noexcept {
    if (const ArrayStorage* Array = std::get_if<ArrayStorage>(&Storage)) {
        return *Array;
    }
    return {};
}

std::span<Json> Json::Elements() noexcept {
    if (auto* Array = std::get_if<ArrayStorage>(&Storage)) {
        return *Array;
    }
    return {};
}

std::span<const JsonMember> Json::Members() const noexcept {
    if (const ObjectStorage* Object = std::get_if<ObjectStorage>(&Storage)) {
        return *Object;
    }
    return {};
}

std::span<JsonMember> Json::Members() noexcept {
    if (auto* Object = std::get_if<ObjectStorage>(&Storage)) {
        return *Object;
    }
    return {};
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
    const auto Slot = std::ranges::lower_bound(Object, Key, std::less<>{}, &JsonMember::Key);
    if (Slot != Object.end() && Slot->Key == Key) {
        return Slot->Value;
    }
    const auto Inserted = Object.insert(Slot, JsonMember{.Key = std::string(Key), .Value = Json{}});
    return Inserted->Value;
}

void Json::PushBack(Json Element) {
    EnsureArray().push_back(std::move(Element));
}

bool Json::Erase(std::string_view Key) {
    auto* Object = std::get_if<ObjectStorage>(&Storage);
    if (Object == nullptr) {
        return false;
    }
    const auto Slot = std::ranges::lower_bound(*Object, Key, std::less<>{}, &JsonMember::Key);
    if (Slot == Object->end() || Slot->Key != Key) {
        return false;
    }
    Object->erase(Slot);
    return true;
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
            (void)Erase(Key);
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
            return std::ranges::equal(Members(), Other.Members(), [](const JsonMember& Lhs, const JsonMember& Rhs) {
                return Lhs.Key == Rhs.Key && Lhs.Value == Rhs.Value;
            });
    }
    return false;
}

Json::Json(const nlohmann::json& Other) {
    switch (Other.type()) {
        case nlohmann::json::value_t::null:
        case nlohmann::json::value_t::discarded:
            break;
        case nlohmann::json::value_t::boolean:
            Storage = *Other.get_ptr<const nlohmann::json::boolean_t*>();
            break;
        case nlohmann::json::value_t::number_integer:
            Storage = static_cast<i64>(*Other.get_ptr<const nlohmann::json::number_integer_t*>());
            break;
        case nlohmann::json::value_t::number_unsigned:
            Storage = static_cast<u64>(*Other.get_ptr<const nlohmann::json::number_unsigned_t*>());
            break;
        case nlohmann::json::value_t::number_float:
            Storage = static_cast<f64>(*Other.get_ptr<const nlohmann::json::number_float_t*>());
            break;
        case nlohmann::json::value_t::string:
            Storage = *Other.get_ptr<const nlohmann::json::string_t*>();
            break;
        case nlohmann::json::value_t::array: {
            ArrayStorage Array;
            Array.reserve(Other.size());
            for (const nlohmann::json& Element : Other) {
                Array.emplace_back(Element);
            }
            Storage = std::move(Array);
            break;
        }
        case nlohmann::json::value_t::object: {
            // nlohmann's object is a std::map, already sorted by key.
            ObjectStorage Object;
            Object.reserve(Other.size());
            for (const auto& [Key, Member] : Other.items()) {
                Object.push_back(JsonMember{.Key = Key, .Value = Json(Member)});
            }
            Storage = std::move(Object);
            break;
        }
        case nlohmann::json::value_t::binary:
            PLANA_ASSERT(false, "binary JSON values have no core::Json form");
            break;
    }
}

bool Json::EqualsNlohmann(const nlohmann::json& Other) const {
    return *this == Json(Other);
}

void to_json(nlohmann::json& Out, const Json& Value) {  // NOLINT(readability-identifier-naming)
    switch (Value.GetKind()) {
        case Json::Kind::Null:
            Out = nullptr;
            return;
        case Json::Kind::Bool:
            Out = std::get<bool>(Value.Storage);
            return;
        case Json::Kind::Integer:
            Out = std::get<i64>(Value.Storage);
            return;
        case Json::Kind::Unsigned:
            Out = std::get<u64>(Value.Storage);
            return;
        case Json::Kind::Number:
            Out = std::get<f64>(Value.Storage);
            return;
        case Json::Kind::String:
            Out = *Value.AsString();
            return;
        case Json::Kind::Array:
            Out = nlohmann::json::array();
            for (const Json& Element : Value.Elements()) {
                nlohmann::json Converted;
                to_json(Converted, Element);
                Out.push_back(std::move(Converted));
            }
            return;
        case Json::Kind::Object:
            Out = nlohmann::json::object();
            for (const auto& [Key, Member] : Value.Members()) {
                to_json(Out[Key], Member);
            }
            return;
    }
}

}  // namespace plana::core
