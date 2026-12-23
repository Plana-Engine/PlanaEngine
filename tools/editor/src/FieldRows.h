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
// arrow, an enum's name), Checked a tick (on a header: it has the remove button), X to W a vector's parts, Fraction a
// ranged number's place between its limits, Options and Selected an enum's names and the index of its value.
struct EditorFieldItem {
    std::string Template;
    std::string Label;
    std::string LabelStyle = "editor_body";
    std::string Tip;
    std::string Value;
    std::string X;
    std::string Y;
    std::string Z;
    std::string W;
    bool Checked = false;
    f32 Fraction = 0.0f;
    // The texture name of a color's swatch.
    std::string Swatch;
    std::vector<std::string> Options;
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class FieldRowKind : u8 {
    Header,
    Group,
    Field,
    Button,
};

// What a section's edits go to: a tuning (tuning_patch), an entity's component (entity_patch), a cooked material's
// live look (material_patch) or the open particle effect (particle_patch).
enum class FieldOwnerKind : u8 {
    Tuning,
    Component,
    Material,
    Particle,
};

// What a button row does to its owner.
enum class FieldButton : u8 {
    Save,
    Reset,
    Add,
    Play,
    Record,
};

// How a particle value is written: alone, as a random range, or as keys over the particle's life. A range or a set of
// keys that holds only one value is written as that value.
enum class ParticleValueShape : u8 {
    Single,
    Range,
    Keys,
};

// Which value of the open effect a row edits: the emitter, the objects down to the section that holds it, and which
// key or range end. ParticlePanel fills and reads it.
struct ParticleValuePlace {
    std::string Emitter;
    std::vector<std::string> Section;
    ParticleValueShape Shape = ParticleValueShape::Single;
    usize Part = 0;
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

// The component, tuning or material a section shows. Section names it in FieldSections, Label is the header's text,
// Owner the component or tuning name or the material path an edit goes to, and Entity the component's entity.
struct FieldSection {
    std::string Section;
    std::string Label;
    FieldOwnerKind OwnerKind = FieldOwnerKind::Tuning;
    std::string Owner;
    std::optional<core::Uuid> Entity;
    // The header has a button that takes the component off the entity.
    bool Removable = false;
};

// What a row stands for: Owner is the component or tuning name or the material path, and the name in FieldSections on
// Header and Group rows; Field and Current are set on Field rows, with Entity when the field is a component's
// (also on the header of one that can be removed), and Button on Button rows.
struct FieldRowSource {
    FieldRowKind Kind = FieldRowKind::Field;
    FieldOwnerKind OwnerKind = FieldOwnerKind::Tuning;
    std::string Owner;
    std::optional<core::Uuid> Entity;
    const core::FieldDescriptor* Field = nullptr;
    core::Json Current;
    FieldButton Button = FieldButton::Save;
    std::optional<ParticleValuePlace> Particle;
};

struct FieldRows {
    std::vector<EditorFieldItem> Items;
    std::vector<FieldRowSource> Sources;

    // Adds a section's header and returns whether its rows are to follow.
    [[nodiscard]] bool AddHeader(std::string_view Section, std::string_view Label, const FieldSections& Sections);
    // Adds a section's header and, when it is open, one row per field of Instance: first the plain fields, then the
    // "Group.Field" ones under a closable row per group (no such row when all fields are in one group). Returns
    // whether the section is open.
    [[nodiscard]] bool AddSection(
        const FieldSection& Section,
        const core::TypeDescriptor& Type,
        const void* Instance,
        const FieldSections& Sections
    );
    // Adds a closable group row (closed until a person opens it) and returns whether its rows are to follow.
    [[nodiscard]] bool AddGroup(std::string_view Group, std::string_view Label, const FieldSections& Sections);
    // Adds the row of the value that Source, a Field row, stands for, and returns it to be changed further.
    EditorFieldItem& AddValue(FieldRowSource Source);
    // Adds one row per field of Instance, all in the current section or group.
    void AddFields(const FieldSection& Section, const core::TypeDescriptor& Type, const void* Instance);
    void AddButton(FieldOwnerKind OwnerKind, std::string_view Owner, FieldButton Button, std::string Label);

    void Append(const FieldRows& Other);

    // Keeps the rows that match Search (MatchesSearch): a section or group whose name matches keeps all its rows, any
    // other keeps its matching rows and its header only if one is left. An empty Search keeps everything.
    void KeepMatching(std::string_view Search);

    [[nodiscard]] const FieldRowSource* Find(const ui::UiRequestedAction& Action) const;

private:
    void AddField(const FieldSection& Section, const core::FieldDescriptor& Field, const void* Instance);
};

// Only fields a save keeps get a row: a transient or read-only one holds what the running game computes.
[[nodiscard]] bool IsShownField(const core::FieldDescriptor& Field);

// A row file of engine://ui/editor/field_rows/, for EditorFieldItem::Template.
[[nodiscard]] std::string FieldRowFile(std::string_view Kind);

// True when Text contains Search, ignoring ASCII case; an empty Search matches everything.
[[nodiscard]] bool MatchesSearch(std::string_view Text, std::string_view Search);

// The field's new value that Action asks for, or nothing: a text field applies its text when editing ends, and text
// that is not a value of the field's kind is ignored.
[[nodiscard]] std::optional<core::Json> ReadFieldEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action);

}  // namespace plana::editor
