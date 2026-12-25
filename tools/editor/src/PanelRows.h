#pragma once

// List rows that more than one panel shows.

#include <string>

#include "plana/core/Reflection.h"

namespace plana::editor {

// One row of a report page (Profiler, Output Log, help). Template names its row file, empty for a line of text; a
// meter row fills Fill (a length such as "40%") of its track, a columns row shows Label, Value, Third and Fourth.
struct EditorReportItem {
    std::string Template;
    std::string Label;
    std::string Value;
    std::string Third;
    std::string Fourth;
    std::string Fill = "0%";
    std::string Style = "editor_body";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

}  // namespace plana::editor
