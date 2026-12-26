#pragma once

#include <algorithm>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Types.h"

namespace plana::test {

// The warnings of one log category while it lives; job threads log too, hence the lock.
class RecordedWarnings final {
public:
    explicit RecordedWarnings(core::LogCategory Category) {
        SinkId = core::Logger::AddSink([this, Category](const core::LogRecord& Record) {
            if (Record.Category == Category && Record.Level == core::LogLevel::Warn) {
                const std::scoped_lock Lock(Mutex);
                Lines.emplace_back(Record.Message);
            }
        });
    }
    ~RecordedWarnings() {
        core::Logger::RemoveSink(SinkId);
    }
    RecordedWarnings(const RecordedWarnings&) = delete;
    RecordedWarnings& operator=(const RecordedWarnings&) = delete;
    RecordedWarnings(RecordedWarnings&&) = delete;
    RecordedWarnings& operator=(RecordedWarnings&&) = delete;

    [[nodiscard]] i64 Count(std::string_view Name, std::string_view Reason) {
        const std::scoped_lock Lock(Mutex);
        return std::ranges::count_if(Lines, [&](const std::string& Line) {
            return Line.contains(Name) && Line.contains(Reason);
        });
    }
    [[nodiscard]] bool Logged(std::string_view Name, std::string_view Reason) {
        return Count(Name, Reason) > 0;
    }

private:
    std::mutex Mutex;
    std::vector<std::string> Lines;
    u64 SinkId = 0;
};

}  // namespace plana::test
