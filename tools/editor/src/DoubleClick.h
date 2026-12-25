#pragma once

#include <string>
#include <string_view>

#include "plana/core/Types.h"

namespace plana::editor {

// Tells a second quick click on the same thing from a first one.
class DoubleClick {
public:
    // Call at every click; true when it is the second one on Thing.
    [[nodiscard]] bool Click(std::string_view Thing, f64 NowSec) {
        constexpr f64 LongestSec = 0.5;
        const bool Second = Clicked == Thing && NowSec - ClickedAtSec <= LongestSec;
        Clicked = Second ? std::string_view() : Thing;
        ClickedAtSec = NowSec;
        return Second;
    }

private:
    std::string Clicked;
    f64 ClickedAtSec = 0.0;
};

}  // namespace plana::editor
