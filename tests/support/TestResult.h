#pragma once

#include <catch2/catch_test_macros.hpp>
#include <string>

#include "plana/core/Result.h"

namespace plana::test {

// The message of a call a test expects to fail; the check fails (and the message is empty) when the call succeeded.
template <typename ValueType>
[[nodiscard]] std::string FailureMessage(const core::Result<ValueType>& Outcome) {
    CHECK_FALSE(Outcome.has_value());
    return Outcome.has_value() ? std::string() : Outcome.error().Message;
}

}  // namespace plana::test
