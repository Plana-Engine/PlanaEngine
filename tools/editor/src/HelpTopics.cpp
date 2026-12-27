#include "HelpTopics.h"

#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace plana::editor {

std::string GetHelpFile(std::string_view Language) {
    return std::format("engine://editor/ui/help_{}.md", Language);
}

std::vector<HelpTopic> ParseHelpTopics(std::string_view Markdown) {
    std::vector<HelpTopic> Topics;
    bool ContinuesLine = false;
    while (!Markdown.empty()) {
        const usize End = Markdown.find('\n');
        std::string_view Line = Markdown.substr(0, End);
        Markdown.remove_prefix(End == std::string_view::npos ? Markdown.size() : End + 1);
        while (!Line.empty() && (Line.back() == '\r' || Line.back() == ' ')) {
            Line.remove_suffix(1);
        }
        while (Line.starts_with(' ')) {
            Line.remove_prefix(1);
        }
        std::string Plain(Line);
        std::erase(Plain, '`');
        Line = Plain;
        const auto TakePrefix = [&Line](std::string_view Prefix) {
            const bool Found = Line.starts_with(Prefix);
            if (Found) {
                Line.remove_prefix(Prefix.size());
            }
            return Found;
        };
        if (TakePrefix("# ")) {
            Topics.push_back(HelpTopic{.Title = std::string(Line)});
            ContinuesLine = false;
            continue;
        }
        if (Line.empty() || Topics.empty()) {
            ContinuesLine = false;
            continue;
        }
        std::vector<HelpLine>& Lines = Topics.back().Lines;
        if (TakePrefix("## ")) {
            Lines.push_back(HelpLine{.Shape = HelpLine::Kind::Heading, .Text = std::string(Line)});
            ContinuesLine = false;
        } else if (TakePrefix("- ")) {
            Lines.push_back(HelpLine{.Shape = HelpLine::Kind::Bullet, .Text = std::string(Line)});
            ContinuesLine = true;
        } else if (ContinuesLine) {
            Lines.back().Text += ' ';
            Lines.back().Text += Line;
        } else {
            Lines.push_back(HelpLine{.Text = std::string(Line)});
            ContinuesLine = true;
        }
    }
    return Topics;
}

std::string FillHelpKeys(std::string_view Text, const EditorKeymap& Keys, std::string_view NoKey) {
    constexpr std::string_view Opening = "{keys:";
    std::string Filled;
    for (usize At = Text.find(Opening); At != std::string_view::npos; At = Text.find(Opening)) {
        const usize End = Text.find('}', At);
        if (End == std::string_view::npos) {
            break;
        }
        Filled += Text.substr(0, At);
        const std::string_view Name = Text.substr(At + Opening.size(), End - At - Opening.size());
        const std::optional<usize> Row = FindShortcutRow(Name);
        const std::string Label = Row.has_value() ? KeyChordLabel(Keys.GetChord(*Row)) : std::string(Name);
        Filled += Label.empty() ? NoKey : std::string_view(Label);
        Text.remove_prefix(End + 1);
    }
    return Filled.append(Text);
}

}  // namespace plana::editor
