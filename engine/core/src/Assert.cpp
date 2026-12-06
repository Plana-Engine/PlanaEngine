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
    try {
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

        if (Message.empty()) {
            LogFormatted(
                LogLevel::Fatal,
                LogCategory::Core,
                Location,
                "Assertion failed: ({}) at {}:{}",
                Expression,
                Location.file_name(),
                Location.line()
            );
        } else {
            LogFormatted(
                LogLevel::Fatal,
                LogCategory::Core,
                Location,
                "Assertion failed: ({}) - {} at {}:{}",
                Expression,
                Message,
                Location.file_name(),
                Location.line()
            );
        }
    } catch (...) {
        std::fputs("[FATAL][Assert] Exception while reporting assertion failure\n", stderr);
    }
    return AssertionAction::Abort;
}

}  // namespace plana::core
