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
// Holds a std::expected<T, core::Error> and keeps its member names (has_value, value, error, value_or). It adds two
// things std::expected does not promise: a dropped Result is a compile error ([[nodiscard]] under the engine's
// warnings-as-errors), and reading the value of a failure or the error of a success aborts in every build
// (std::expected throws from value() and is undefined for *, -> and error()).

#include <expected>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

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

template <typename T>
class Result;

// The failure side of a Result while it is being returned. Only core::Fail makes one and only Result reads it, so a
// std::unexpected or a bare Error does not compile as a failure.
class Unexpected final {
    explicit Unexpected(Error InFailure)
        : Failure(std::move(InFailure)) {}

    friend Unexpected Fail(ErrorCode Code, std::string Message);
    friend Unexpected Fail(Error Failure);
    template <typename T>
    friend class Result;

    Error Failure;
};

[[nodiscard]] inline Unexpected Fail(ErrorCode Code, std::string Message) {
    return Unexpected(Error{.Code = Code, .Message = std::move(Message)});
}

// Passes an error from a callee up, usually with context: return core::Fail(Loaded.error().WithContext("scene"));
[[nodiscard]] inline Unexpected Fail(Error Failure) {
    return Unexpected(std::move(Failure));
}

// Result<void> is a call with nothing to return but more than one way to fail: `return {};` is success.
template <typename T>
class [[nodiscard]] Result final {
    static_assert(!std::is_reference_v<T>, "Result holds values; return a pointer for a reference");
    static_assert(!std::is_same_v<std::remove_cv_t<T>, Error>, "Result<Error> cannot tell failure from success");

    // T&, const T& and T&&, or void for Result<void>, where `void&` would not compile even in an unused declaration.
    using Reference = std::add_lvalue_reference_t<T>;
    using ConstReference = std::add_lvalue_reference_t<const T>;
    using RvalueReference = std::add_rvalue_reference_t<T>;

public:
    using value_type = T;  // NOLINT(readability-identifier-naming): std::expected name

    Result()
        requires(std::is_void_v<T>)
    = default;

    template <typename ValueType = T>
        requires(
            !std::is_void_v<T> && std::is_convertible_v<ValueType &&, T> &&
            !std::is_same_v<std::remove_cvref_t<ValueType>, Result> &&
            !std::is_same_v<std::remove_cvref_t<ValueType>, Unexpected>
        )
    Result(ValueType&& InValue)  // implicit: a value converts, like std::expected
        : Storage(std::in_place, std::forward<ValueType>(InValue)) {}

    Result(Unexpected InFailure)  // implicit: core::Fail converts, like std::unexpected
        : Storage(std::unexpect, std::move(InFailure.Failure)) {}

    [[nodiscard]] bool has_value() const {  // NOLINT(readability-identifier-naming): std::expected name
        return Storage.has_value();
    }
    [[nodiscard]] explicit operator bool() const {
        return has_value();
    }

    // Reading the value: const overloads with written-out return types. clang-tidy's unchecked-optional-access follows
    // an optional inside a Result (`if (Port->has_value()) { Use(**Port); }`) only through these, not through `this`
    // parameters or `auto&`.
    // NOLINTNEXTLINE(readability-identifier-naming): std::expected name
    [[nodiscard]] Reference value() &
        requires(!std::is_void_v<T>)
    {
        PLANA_VERIFY(has_value(), "Result::value() on a failure: {}", Storage.error().Message);
        return Storage.value();
    }
    // NOLINTNEXTLINE(readability-identifier-naming): std::expected name
    [[nodiscard]] ConstReference value() const&
        requires(!std::is_void_v<T>)
    {
        PLANA_VERIFY(has_value(), "Result::value() on a failure: {}", Storage.error().Message);
        return Storage.value();
    }
    // NOLINTNEXTLINE(readability-identifier-naming): std::expected name
    [[nodiscard]] RvalueReference value() &&
        requires(!std::is_void_v<T>)
    {
        PLANA_VERIFY(has_value(), "Result::value() on a failure: {}", Storage.error().Message);
        return std::move(Storage).value();
    }
    [[nodiscard]] Reference operator*() &
        requires(!std::is_void_v<T>)
    {
        return value();
    }
    [[nodiscard]] ConstReference operator*() const&
        requires(!std::is_void_v<T>)
    {
        return value();
    }
    [[nodiscard]] RvalueReference operator*() &&
        requires(!std::is_void_v<T>)
    {
        return std::move(*this).value();
    }
    [[nodiscard]] T* operator->()
        requires(!std::is_void_v<T>)
    {
        return &value();
    }
    [[nodiscard]] const T* operator->() const
        requires(!std::is_void_v<T>)
    {
        return &value();
    }

    // The value, or Fallback when this is a failure (the error is dropped: log it first if it matters).
    template <typename SelfType, typename FallbackType>
        requires(!std::is_void_v<T>)
    [[nodiscard]] T value_or(  // NOLINT(readability-identifier-naming): std::expected name
        this SelfType&& Self,
        FallbackType&& Fallback
    ) {
        return std::forward<SelfType>(Self).Storage.value_or(std::forward<FallbackType>(Fallback));
    }

    template <typename SelfType>
    [[nodiscard]] auto&& error(this SelfType&& Self) {  // NOLINT(readability-identifier-naming): std::expected name
        PLANA_VERIFY(!Self.has_value(), "Result::error() on a success");
        return std::forward<SelfType>(Self).Storage.error();
    }

private:
    std::expected<T, Error> Storage;
};

}  // namespace plana::core
