#pragma once

// core::Result<T>: the value of a call that can fail for more than one reason, or the core::Error saying why.
// A lookup with a single way to fail (TryGet, Find*, Is*) keeps bool, std::optional or a pointer instead.
//
//   core::Result<std::string> ReadText(std::string_view Path);
//
//   if (!Exists) { return core::Fail(core::ErrorCode::NotFound, std::format("'{}': no such file", Path)); }
//   return Text;                                                   // success: the value converts
//
//   core::Result<std::string> Text = Vfs.ReadText(Path);
//   if (!Text) { return core::Fail(Text.error().WithContext("spring bone")); }   // "spring bone: '...': no such file"
//   Parse(*Text);
//
// Member names follow C++23 std::expected (has_value, value, error, value_or), so moving to
// std::expected<T, core::Error> later changes this file only. The class is [[nodiscard]]: a dropped Result is a
// compile error under the engine's warnings-as-errors. Reading value() of a failed Result is a bug and aborts.

#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>

#include "plana/core/Assert.h"
#include "plana/core/Types.h"

namespace plana::core {

// What kind of failure, for callers that act differently on it (and for tests, which should compare the code rather
// than the wording of the message). One shared list for every module: pick the closest kind and say the rest in the
// message.
enum class ErrorCode : u8 {
    // a file, asset, entity, key or command that does not exist
    NotFound,
    // input that exists but is malformed or out of range (parse errors, schema mismatches)
    InvalidData,
    // a valid request this build, device or format version cannot do
    Unsupported,
    // the operating system refused or failed a read or write
    IoFailed,
    // the GPU device or another external device stopped working
    DeviceLost,
    // the request is not allowed in the current state (wrong mode, owned component, duplicate uuid)
    Refused,
    // stopped on purpose before it finished
    Cancelled,
    // an engine invariant broke: a bug, not bad input
    Internal,
};

struct Error {
    ErrorCode Code = ErrorCode::Internal;
    // Read by people and agents in logs: say what failed and with which input. Each caller that passes the error
    // up puts its own context in front (WithContext).
    std::string Message;

    // "<Context>: <Message>", so the full chain reads from the outermost caller down to the first failure.
    [[nodiscard]] Error WithContext(std::string_view Context) const& {
        return Error{.Code = Code, .Message = std::string(Context) + ": " + Message};
    }
    [[nodiscard]] Error WithContext(std::string_view Context) && {
        Message.insert(0, std::string(Context) + ": ");
        return std::move(*this);
    }
};

// The failure side of a Result while it is being returned; made only by core::Fail (std::unexpected<Error>).
class Unexpected final {
public:
    [[nodiscard]] const Error& error() const& {  // NOLINT(readability-identifier-naming): std::unexpected name
        return Failure;
    }
    [[nodiscard]] Error&& error() && {  // NOLINT(readability-identifier-naming): std::unexpected name
        return std::move(Failure);
    }

private:
    explicit Unexpected(Error InFailure)
        : Failure(std::move(InFailure)) {}

    friend Unexpected Fail(ErrorCode Code, std::string Message);
    friend Unexpected Fail(Error Failure);

    Error Failure;
};

[[nodiscard]] inline Unexpected Fail(ErrorCode Code, std::string Message) {
    return Unexpected(Error{.Code = Code, .Message = std::move(Message)});
}

// Passes an error from a callee up, usually with context: return core::Fail(Loaded.error().WithContext("scene"));
[[nodiscard]] inline Unexpected Fail(Error Failure) {
    return Unexpected(std::move(Failure));
}

template <typename T>
class [[nodiscard]] Result final {
    static_assert(!std::is_reference_v<T>, "Result holds values; return a pointer for a reference");
    static_assert(!std::is_same_v<std::remove_cv_t<T>, Error>, "Result<Error> cannot tell failure from success");

public:
    using value_type = T;  // NOLINT(readability-identifier-naming): std::expected name

    template <typename ValueType = T>
        requires(
            std::is_convertible_v<ValueType &&, T> && !std::is_same_v<std::remove_cvref_t<ValueType>, Result> &&
            !std::is_same_v<std::remove_cvref_t<ValueType>, Unexpected>
        )
    Result(ValueType&& InValue)  // implicit: a value converts, like std::expected
        : Storage(std::in_place_index<0>, std::forward<ValueType>(InValue)) {}

    Result(Unexpected InFailure)  // implicit: core::Fail converts, like std::unexpected
        : Storage(std::in_place_index<1>, std::move(InFailure).error()) {}

    [[nodiscard]] bool has_value() const {  // NOLINT(readability-identifier-naming): std::expected name
        return Storage.index() == 0;
    }
    [[nodiscard]] explicit operator bool() const {
        return has_value();
    }

    [[nodiscard]] T& value() & {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(has_value(), "Result::value() on a failure: {}", std::get<1>(Storage).Message);
        return std::get<0>(Storage);
    }
    [[nodiscard]] const T& value() const& {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(has_value(), "Result::value() on a failure: {}", std::get<1>(Storage).Message);
        return std::get<0>(Storage);
    }
    [[nodiscard]] T&& value() && {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(has_value(), "Result::value() on a failure: {}", std::get<1>(Storage).Message);
        return std::get<0>(std::move(Storage));
    }

    [[nodiscard]] T& operator*() & {
        return value();
    }
    [[nodiscard]] const T& operator*() const& {
        return value();
    }
    [[nodiscard]] T&& operator*() && {
        return std::move(*this).value();
    }
    [[nodiscard]] T* operator->() {
        return &value();
    }
    [[nodiscard]] const T* operator->() const {
        return &value();
    }

    // The value, or Fallback when this is a failure (the error is dropped: log it first if it matters).
    template <typename FallbackType>
    [[nodiscard]] T value_or(FallbackType&& Fallback) const& {  // NOLINT(readability-identifier-naming): std name
        return has_value() ? std::get<0>(Storage) : static_cast<T>(std::forward<FallbackType>(Fallback));
    }
    template <typename FallbackType>
    [[nodiscard]] T value_or(FallbackType&& Fallback) && {  // NOLINT(readability-identifier-naming): std name
        return has_value() ? std::get<0>(std::move(Storage)) : static_cast<T>(std::forward<FallbackType>(Fallback));
    }

    [[nodiscard]] const Error& error() const& {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(!has_value(), "Result::error() on a success");
        return std::get<1>(Storage);
    }
    [[nodiscard]] Error&& error() && {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(!has_value(), "Result::error() on a success");
        return std::get<1>(std::move(Storage));
    }

private:
    std::variant<T, Error> Storage;
};

// A call with nothing to return but more than one way to fail. `return {};` is success.
template <>
class [[nodiscard]] Result<void> final {
public:
    using value_type = void;  // NOLINT(readability-identifier-naming): std::expected name

    Result() = default;
    Result(Unexpected InFailure)  // implicit: core::Fail converts, like std::unexpected
        : Failure(std::move(InFailure).error())
        , Failed(true) {}

    [[nodiscard]] bool has_value() const {  // NOLINT(readability-identifier-naming): std::expected name
        return !Failed;
    }
    [[nodiscard]] explicit operator bool() const {
        return has_value();
    }

    [[nodiscard]] const Error& error() const& {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(Failed, "Result::error() on a success");
        return Failure;
    }
    [[nodiscard]] Error&& error() && {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(Failed, "Result::error() on a success");
        return std::move(Failure);
    }

private:
    Error Failure;
    bool Failed = false;
};

}  // namespace plana::core
