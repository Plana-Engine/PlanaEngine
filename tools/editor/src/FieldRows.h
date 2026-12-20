#pragma once

// The rows of the Details and World Settings pages: one header row per component or tuning, then one row per reflected
// field, each copying the row file that fits the field (engine://ui/editor/field_rows/). A row never writes the
// value: ReadFieldEdit turns the row's action into the field's new JSON value, which the Editor sends through the edit
// command, as an agent would (AGENTS.md rule `shared-editor-commands`).

#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::editor {

// One row of a field list. Template names its row file, empty for a text field; Value is the shown value (a header's
// arrow, an enum's name), X to W a vector's parts, Fraction a ranged number's place between its limits, Options and
// Selected an enum's names and the index of its value.
struct EditorFieldItem {
    std::string Template;
    std::string Label;
    std::string Tip;
    std::string Value;
    std::string X;
    std::string Y;
    std::string Z;
    std::string W;
    bool Checked = false;
    f32 Fraction = 0.0f;
    std::vector<std::string> Options;
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class FieldRowKind : u8 {
    Header,
    Field,
    Button,
    Note,
};

// What a row stands for: Owner is the component or tuning name; Field and Current are set on Field rows.
struct FieldRowSource {
    FieldRowKind Kind = FieldRowKind::Note;
    std::string Owner;
    const core::FieldDescriptor* Field = nullptr;
    core::Json Current;
};

struct FieldRows {
    std::vector<EditorFieldItem> Items;
    std::vector<FieldRowSource> Sources;

    void AddHeader(std::string_view Owner, bool Open);
    // Adds one row per field of Instance; read-only rows when Editable is false or the field is not editable.
    void AddFields(std::string_view Owner, const core::TypeDescriptor& Type, const void* Instance, bool Editable);
    void AddButton(std::string_view Owner, std::string Label);
    void AddNote(std::string Label, std::string Value);

    // Keeps the rows that match Search (MatchesSearch): a section whose name matches keeps all its rows, any other
    // keeps its matching rows and its header only if one is left. An empty Search keeps everything.
    void KeepMatching(std::string_view Search);

    [[nodiscard]] const FieldRowSource* Find(const ui::UiRequestedAction& Action) const;
};

// True when Text contains Search, ignoring ASCII case; an empty Search matches everything.
[[nodiscard]] bool MatchesSearch(std::string_view Text, std::string_view Search);

// The field's new value that Action asks for, or nothing: a text field applies its text when editing ends, and text
// that is not a value of the field's kind is ignored.
[[nodiscard]] std::optional<core::Json> ReadFieldEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action);

}  // namespace plana::editor
