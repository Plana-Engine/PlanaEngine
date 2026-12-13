#include <catch2/catch_test_macros.hpp>
#include <expected>
#include <memory>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include "plana/core/Result.h"

namespace {

using plana::i32;
using plana::core::Error;
using plana::core::ErrorCode;
using plana::core::Fail;
using plana::core::Result;

// core::Fail is the only way to make a failure.
static_assert(std::is_constructible_v<Result<i32>, decltype(Fail(Error{}))>);
static_assert(!std::is_constructible_v<Result<i32>, std::unexpected<Error>>);
static_assert(!std::is_constructible_v<Result<i32>, Error>);
static_assert(!std::is_constructible_v<Result<void>, std::unexpected<Error>>);
static_assert(!std::is_constructible_v<Result<void>, Error>);
static_assert(!std::is_constructible_v<plana::core::Unexpected, Error>);

Result<i32> ParsePositive(i32 Input) {
    if (Input < 0) {
        return Fail(ErrorCode::InvalidData, "negative");
    }
    if (Input == 0) {
        return Fail(ErrorCode::NotFound, "zero");
    }
    return Input;
}

Result<std::string> LoadNamed(i32 Input) {
    Result<i32> Parsed = ParsePositive(Input);
    if (!Parsed) {
        return Fail(Parsed.error().WithContext("load 'door'"));
    }
    return "door#" + std::to_string(*Parsed);
}

Result<void> CheckEven(i32 Input) {
    if (Input % 2 != 0) {
        return Fail(ErrorCode::Refused, "odd");
    }
    return {};
}

}  // namespace

TEST_CASE("Result holds the value on success", "[core][result]") {
    const Result<i32> Parsed = ParsePositive(7);
    REQUIRE(Parsed.has_value());
    REQUIRE(static_cast<bool>(Parsed));
    REQUIRE(Parsed.value() == 7);
    REQUIRE(*Parsed == 7);
    REQUIRE(Parsed.value_or(-1) == 7);
}

TEST_CASE("Result holds the error code and message on failure", "[core][result]") {
    const Result<i32> Negative = ParsePositive(-3);
    REQUIRE_FALSE(Negative.has_value());
    REQUIRE_FALSE(static_cast<bool>(Negative));
    REQUIRE(Negative.error().Code == ErrorCode::InvalidData);
    REQUIRE(Negative.error().Message == "negative");
    REQUIRE(Negative.value_or(-1) == -1);

    const Result<i32> Zero = ParsePositive(0);
    REQUIRE(Zero.error().Code == ErrorCode::NotFound);
    REQUIRE(Zero.error().Message == "zero");
}

TEST_CASE("Passing an error up puts each caller's context in front and keeps the code", "[core][result]") {
    const Result<std::string> Loaded = LoadNamed(-1);
    REQUIRE_FALSE(Loaded);
    REQUIRE(Loaded.error().Code == ErrorCode::InvalidData);
    REQUIRE(Loaded.error().Message == "load 'door': negative");

    const Error Outer = Loaded.error().WithContext("scene 'lobby'");
    REQUIRE(Outer.Code == ErrorCode::InvalidData);
    REQUIRE(Outer.Message == "scene 'lobby': load 'door': negative");
    // The const overload copies: the original keeps its message.
    REQUIRE(Loaded.error().Message == "load 'door': negative");

    const Result<std::string> Found = LoadNamed(4);
    REQUIRE(Found);
    REQUIRE(*Found == "door#4");
    REQUIRE(Found->size() == 6);
}

TEST_CASE("Result moves its value and error out without copying", "[core][result]") {
    Result<std::unique_ptr<i32>> Owned = std::make_unique<i32>(5);
    REQUIRE(Owned);
    REQUIRE(**Owned == 5);
    const std::unique_ptr<i32> Taken = std::move(Owned).value();
    REQUIRE(*Taken == 5);

    Result<std::unique_ptr<i32>> Dereferenced = std::make_unique<i32>(6);
    const std::unique_ptr<i32> TakenByStar = *std::move(Dereferenced);
    REQUIRE(*TakenByStar == 6);

    Result<std::vector<i32>> Numbers = std::vector<i32>{1, 2, 3};
    Numbers->push_back(4);
    Numbers.value().push_back(5);
    (*Numbers).push_back(6);
    REQUIRE(Numbers->size() == 6);
    const std::vector<i32> NumbersTaken = std::move(Numbers).value_or(std::vector<i32>{});
    REQUIRE(NumbersTaken == std::vector<i32>{1, 2, 3, 4, 5, 6});

    Result<std::vector<i32>> Missing = Fail(ErrorCode::IoFailed, "disk");
    const std::vector<i32> Fallback = std::move(Missing).value_or(std::vector<i32>{9});
    REQUIRE(Fallback == std::vector<i32>{9});

    Result<i32> Failed = Fail(ErrorCode::DeviceLost, "gpu");
    const Error Moved = std::move(Failed).error();
    REQUIRE(Moved.Code == ErrorCode::DeviceLost);
    REQUIRE(Moved.Message == "gpu");

    const Error Chained =
        Error{.Code = ErrorCode::Cancelled, .Message = "stopped"}.WithContext("cook").WithContext("batch");
    REQUIRE(Chained.Code == ErrorCode::Cancelled);
    REQUIRE(Chained.Message == "batch: cook: stopped");
}

TEST_CASE("Result<void> is success by default and carries an error on failure", "[core][result]") {
    const Result<void> Even = CheckEven(2);
    REQUIRE(Even.has_value());
    REQUIRE(static_cast<bool>(Even));

    const Result<void> Odd = CheckEven(3);
    REQUIRE_FALSE(Odd.has_value());
    REQUIRE_FALSE(Odd);
    REQUIRE(Odd.error().Code == ErrorCode::Refused);
    REQUIRE(Odd.error().Message == "odd");

    Result<void> Unsupported = Fail(Error{.Code = ErrorCode::Unsupported, .Message = "format 2"});
    const Error Taken = std::move(Unsupported).error();
    REQUIRE(Taken.Code == ErrorCode::Unsupported);
    REQUIRE(Taken.Message == "format 2");
}

TEST_CASE("A default Error is an internal failure", "[core][result]") {
    const Error Default;
    REQUIRE(Default.Code == ErrorCode::Internal);
    REQUIRE(Default.Message.empty());
}
