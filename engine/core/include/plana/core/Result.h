#pragma once

#include <expected>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>

#include "plana/core/Assert.h"
#include "plana/core/Types.h"

namespace plana::core {

enum class ErrorCode : u8 {
    NotFound,
    InvalidData,
    Unsupported,
    IoFailed,
    DeviceLost,
    Refused,
    Cancelled,
    Internal,
};

struct Error {
    ErrorCode Code = ErrorCode::Internal;
    std::string Message;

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

[[nodiscard]] inline Unexpected Fail(Error Failure) {
    return Unexpected(std::move(Failure));
}

template <typename T>
class [[nodiscard]] Result final {
    static_assert(!std::is_reference_v<T>, "Result holds values; return a pointer for a reference");
    static_assert(!std::is_same_v<std::remove_cv_t<T>, Error>, "Result<Error> cannot tell failure from success");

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
    // NOLINTNEXTLINE(google-explicit-constructor): a value converts implicitly, like std::expected
    Result(ValueType&& InValue)
        : Storage(std::in_place, std::forward<ValueType>(InValue)) {}

    // NOLINTNEXTLINE(google-explicit-constructor): core::Fail converts implicitly, like std::unexpected
    Result(Unexpected InFailure)
        : Storage(std::unexpect, std::move(InFailure.Failure)) {}

    [[nodiscard]] bool has_value() const {  // NOLINT(readability-identifier-naming): std::expected name
        return Storage.has_value();
    }
    [[nodiscard]] explicit operator bool() const {
        return has_value();
    }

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

    template <typename SelfType, typename FallbackType>
        requires(!std::is_void_v<T>)
    [[nodiscard]] T value_or(  // NOLINT(readability-identifier-naming): std::expected name
        this SelfType&& Self,
        FallbackType&& Fallback) {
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
