#include "plana/games/showcase/ui_showcase/Numbers.h"

#include <format>

namespace plana::games::showcase {

std::string WithCommas(u32 Number) {
    std::string Text = std::format("{}", Number);
    for (usize End = Text.size(); End > 3; End -= 3) {
        Text.insert(End - 3, 1, ',');
    }
    return Text;
}

}  // namespace plana::games::showcase
