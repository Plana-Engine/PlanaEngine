#pragma once

// The rows of the Details and World Settings pages: one header row per component or tuning, then one row per reflected
// field, each copying the row file that fits the field (engine://ui/editor/field_rows/). A row never writes the
// value: ReadFieldEdit turns the row's action into the field's new JSON value, which the Editor sends through the edit
// command, as an agent would (AGENTS.md rule `shared-editor-commands`).

#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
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
    Group,
    Field,
    Button,
    Note,
};

// Which sections and groups show their rows. Sections start open and groups closed; a click on the header flips one.
struct FieldSections {
    std::set<std::string, std::less<>> Flipped;
    // While a search is typed everything is open, so the search reaches every field.
    bool ShowAll = false;

    [[nodiscard]] bool IsSectionOpen(std::string_view Section) const {
        return ShowAll || !Flipped.contains(Section);
    }
    [[nodiscard]] bool IsGroupOpen(std::string_view Group) const {
        return ShowAll || Flipped.contains(Group);
    }
    void Flip(const std::string& Name);
};

// The component or tuning a section shows. Section names it in FieldSections, Label is the header's text, Owner the
// component or tuning name an edit goes to, and Entity the component's entity (nothing for a tuning).
struct FieldSection {
    std::string Section;
    std::string Label;
    std::string Owner;
    std::optional<core::Uuid> Entity;
};

// What a row stands for: Owner is the component or tuning name, and the name in FieldSections on Header and Group rows;
// Field and Current are set on Field rows, with Entity when the field is a component's.
struct FieldRowSource {
    FieldRowKind Kind = FieldRowKind::Note;
    std::string Owner;
    std::optional<core::Uuid> Entity;
    const core::FieldDescriptor* Field = nullptr;
    core::Json Current;
};

struct FieldRows {
    std::vector<EditorFieldItem> Items;
    std::vector<FieldRowSource> Sources;

    // Adds a section's header and returns whether its rows are to follow.
    [[nodiscard]] bool AddHeader(std::string_view Section, std::string_view Label, const FieldSections& Sections);
    // Adds a section's header and, when it is open, one row per field of Instance: first the plain fields, then the
    // "Group.Field" ones under a closable row per group (no such row when all fields are in one group). The rows are
    // read-only when Editable is false or the field is not editable. Returns whether the section is open.
    [[nodiscard]] bool AddSection(
        const FieldSection& Section,
        const core::TypeDescriptor& Type,
        const void* Instance,
        bool Editable,
        const FieldSections& Sections
    );
    void AddButton(std::string_view Owner, std::string Label);
    void AddNote(std::string Label, std::string Value);

    void Append(const FieldRows& Other);

    // Keeps the rows that match Search (MatchesSearch): a section or group whose name matches keeps all its rows, any
    // other keeps its matching rows and its header only if one is left. An empty Search keeps everything.
    void KeepMatching(std::string_view Search);

    [[nodiscard]] const FieldRowSource* Find(const ui::UiRequestedAction& Action) const;
};

// True when Text contains Search, ignoring ASCII case; an empty Search matches everything.
[[nodiscard]] bool MatchesSearch(std::string_view Text, std::string_view Search);

// The field's new value that Action asks for, or nothing: a text field applies its text when editing ends, and text
// that is not a value of the field's kind is ignored.
[[nodiscard]] std::optional<core::Json> ReadFieldEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action);

}  // namespace plana::editor
