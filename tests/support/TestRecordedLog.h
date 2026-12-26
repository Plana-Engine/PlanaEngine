#pragma once

#include <algorithm>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Log.h"
#include "plana/core/Types.h"

namespace plana::test {

// The lines of one log category and level while it lives; job threads log too, hence the lock.
class RecordedLog final {
public:
    explicit RecordedLog(core::LogCategory Category, core::LogLevel Level = core::LogLevel::Warn) {
        SinkId = core::Logger::AddSink([this, Category, Level](const core::LogRecord& Record) {
            if (Record.Category == Category && Record.Level == Level) {
                const std::scoped_lock Lock(Mutex);
                Lines.emplace_back(Record.Message);
            }
        });
    }
    ~RecordedLog() {
        core::Logger::RemoveSink(SinkId);
    }
    RecordedLog(const RecordedLog&) = delete;
    RecordedLog& operator=(const RecordedLog&) = delete;
    RecordedLog(RecordedLog&&) = delete;
    RecordedLog& operator=(RecordedLog&&) = delete;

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
