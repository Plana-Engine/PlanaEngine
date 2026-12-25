#include "plana/core/Assert.h"

#include <cstdio>
#include <mutex>
#include <utility>

#include "plana/core/Log.h"

namespace plana::core {

namespace {

struct AssertionState {
    std::mutex Mutex;
    AssertionHandler Handler;
};

AssertionState& GetAssertionState() {
    static AssertionState State;
    return State;
}

}  // namespace

void SetAssertionHandler(AssertionHandler Handler) {
    auto& State = GetAssertionState();
    std::scoped_lock Lock(State.Mutex);
    State.Handler = std::move(Handler);
}

void ResetAssertionHandler() {
    SetAssertionHandler(nullptr);
}

AssertionAction ReportAssertionFailure(
    std::string_view Expression,
    std::string_view Message,
    std::source_location Location
) noexcept {
    AssertionHandler CustomHandler;
    {
        auto& State = GetAssertionState();
        std::scoped_lock Lock(State.Mutex);
        CustomHandler = State.Handler;
    }

    const AssertionInfo Info{
        .Expression = Expression,
        .Message = Message,
        .Location = Location,
    };

    if (CustomHandler) {
        return CustomHandler(Info);
    }

    const std::string_view System = GetLogContext().SystemName;
    LogFormatted(
        LogLevel::Fatal,
        LogCategory::Core,
        Location,
        "Assertion failed{}{}: ({}){}{} at {}:{}",
        System.empty() ? "" : " in system ",
        System,
        Expression,
        Message.empty() ? "" : " - ",
        Message,
        Location.file_name(),
        Location.line()
    );
    return AssertionAction::Abort;
}

}  // namespace plana::core
