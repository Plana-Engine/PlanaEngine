#pragma once

// The rows of the Details, Env. Mixer and Project Settings pages: one header row per component or tuning, then one
// row per reflected field, each copying the row file that fits the field (engine://editor/ui/field_rows/). A row never
// writes the value: ReadFieldEdit turns the row's action into the field's new JSON value, which the Editor sends
// through the edit command, as an agent would (AGENTS.md rule `shared-editor-commands`).

#include <array>
#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/ui/UiWorld.h"

namespace plana::editor {

// One row of a field list. Template names its row file, empty for a text field; Value is the shown value (a header's
// arrow, an enum's name), Checked a tick (on a header: it has the remove button; on a color: it has an alpha; on a
// pick row: it can be picked in the viewport), X to W a vector's parts, Fraction a ranged number's place between its
// limits, Options and Selected an enum's names and the index of its value.
struct EditorFieldItem {
    // The UiList keeps the row while other rows come and go around it.
    std::string Key;
    std::string Template;
    std::string Label;
    std::string LabelStyle = "editor_body";
    std::string Tip;
    // Said in small letters at the right end of a header, such as the entity its values are saved on.
    std::string Note;
    std::string Value;
    // The text style of an entity link's name.
    std::string ValueStyle = "editor_body";
    // The number's unit ("m"), shown at the right end of its field.
    std::string Unit;
    std::string X;
    std::string Y;
    std::string Z;
    std::string W;
    bool Checked = false;
    // An optional field's row has a tick that sets the field or leaves it unset.
    bool IsOptional = false;
    bool IsSet = false;
    // The row has a button that puts back the value it started from.
    bool CanReset = false;
    f32 Fraction = 0.0f;
    // No limits: the slider scales the number by how far it is dragged from its middle.
    bool Endless = false;
    // The name of the drawing that shows a color or keys; a click on it opens the value editor.
    std::string Drawing;
    std::vector<std::string> Options;
    u32 Selected = 0;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

enum class FieldRowKind : u8 {
    Header,
    Group,
    // The closable row over a group's own advanced fields.
    Subgroup,
    Field,
    KeysHeading,
    Keys,
    Button,
};

// What a section's edits go to: a tuning (tuning_patch), an entity's component (entity_patch), a cooked material's
// live look (material_patch), the open particle effect (particle_patch) or the joint of a humanoid bone
// (humanoid_save).
enum class FieldOwnerKind : u8 {
    Tuning,
    Component,
    Material,
    Particle,
    HumanoidBone,
};

// What a button row does to its owner.
enum class FieldButton : u8 {
    Save,
    Reset,
    Add,
    Play,
    Record,
    Pick,
};

// How a particle value is written: alone, as a random range, or as keys over the particle's life. A range or a set of
// keys that holds only one value is written as that value.
enum class ParticleValueShape : u8 {
    Single,
    Range,
    Keys,
};

// Which value of the open effect a row edits: the emitter, the objects down to the section that holds it, and how it is
// written. ParticlePanel fills and reads it.
struct ParticleValuePlace {
    std::string Emitter;
    std::vector<std::string> Section;
    ParticleValueShape Shape = ParticleValueShape::Single;
    // Which end of a color range.
    usize Part = 0;

    bool operator==(const ParticleValuePlace&) const = default;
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
class TypedAngles;

struct FieldSection {
    std::string Section;
    std::string Label;
    FieldOwnerKind OwnerKind = FieldOwnerKind::Tuning;
    std::string Owner;
    std::optional<core::Uuid> Entity;
    // Where the fields are inside a tuning's JSON, outermost key first; empty for the tuning's own fields.
    std::vector<std::string> Path;
    // The header has a button that takes the component off the entity.
    bool Removable = false;
    const TypedAngles* Angles = nullptr;
};

// What a row stands for: Owner is the component or tuning name or the material path, and the name in FieldSections on
// the rows that open and close (OpensRows); Field and Current are set on Field rows (a Keys row, an input key list with
// a text field per device, has no Field), with Entity when the field is a component's (also on the header of one that
// can be removed), and Button on Button rows.
struct FieldRowSource {
    FieldRowKind Kind = FieldRowKind::Field;
    FieldOwnerKind OwnerKind = FieldOwnerKind::Tuning;
    std::string Owner;
    std::optional<core::Uuid> Entity;
    const core::FieldDescriptor* Field = nullptr;
    // The value's place in the owner's JSON, outermost key first; a list element is its index.
    std::vector<std::string> Path;
    core::Json Current;
    // The field is optional and unset: Current is the value it starts from, and only the row's tick sets it.
    bool Unset = false;
    // The value the field starts from, while it holds another one.
    std::optional<core::Json> StartValue;
    FieldButton Button = FieldButton::Save;
    std::optional<ParticleValuePlace> Particle;

    void ReadField(const core::FieldDescriptor& Shown, const void* Instance);
    // A click on the row shows or hides the rows under it.
    [[nodiscard]] bool OpensRows() const noexcept;
    [[nodiscard]] bool IsColor() const noexcept;
    // The value is a list of [life, value] keys.
    [[nodiscard]] bool HasLifeKeys() const noexcept;
    // Both are the row of one field, whatever it holds now.
    [[nodiscard]] bool IsSameField(const FieldRowSource& Other) const noexcept;
};

// The angles a person typed into rotations. A rotation alone reads back as other angles that mean the same (100, 0, 0
// as 80, 180, 180), so these are shown for as long as the rotation is still theirs.
class TypedAngles {
public:
    void Remember(const FieldRowSource& Row, const core::Json& Typed);
    void Show(FieldRowSource& Row) const;
    // Names the field across frames, whose rows are made anew.
    [[nodiscard]] static std::string KeyOf(const FieldRowSource& Row);

private:
    std::map<std::string, core::Json, std::less<>> Angles;
};

// The actions of the row files.
inline constexpr std::array FieldRowActions = {
    "editor.field_drop"_id,   "editor.field_header"_id,
    "editor.field_text"_id,   "editor.field_bool"_id,
    "editor.field_set"_id,    "editor.field_slider"_id,
    "editor.field_drag"_id,   "editor.field_drag_x"_id,
    "editor.field_drag_y"_id, "editor.field_drag_z"_id,
    "editor.field_drag_w"_id, "editor.field_x"_id,
    "editor.field_y"_id,      "editor.field_z"_id,
    "editor.field_w"_id,      "editor.field_enum"_id,
    "editor.field_button"_id, "editor.field_remove"_id,
    "editor.field_open"_id,   "editor.field_key_add"_id,
    "editor.field_pick"_id,   "editor.field_pick_in_viewport"_id,
    "editor.field_reset"_id,
};

struct FieldRows {
    std::vector<EditorFieldItem> Items;
    std::vector<FieldRowSource> Sources;

    // Adds a section's header and returns whether its rows are to follow.
    [[nodiscard]] bool AddHeader(std::string_view Section, std::string_view Label, const FieldSections& Sections);
    // Adds a section's header and, when it is open, one row per field of Instance: first the plain fields, then the
    // "Group.Field" ones under a closable row per group (no such row when all fields are in one group). Fields marked
    // FieldFlags::Advanced come last, under a closed Advanced row of the section or of their group.
    void AddSection(
        const FieldSection& Section,
        const core::TypeDescriptor& Type,
        const void* Instance,
        const FieldSections& Sections
    );
    // Adds a closable group row and returns whether its rows are to follow.
    [[nodiscard]] bool AddGroup(
        std::string_view Group,
        std::string_view Label,
        const FieldSections& Sections,
        bool StartsOpen = false
    );
    // Adds the row of the value that Source, a Field row, stands for, and returns it to be changed further.
    EditorFieldItem& AddValue(FieldRowSource Source);
    // Adds one row per field of Instance, all in the current section or group.
    void AddFields(const FieldSection& Section, const core::TypeDescriptor& Type, const void* Instance);
    // The rows of one group: its usual fields, then its advanced ones under a closed row.
    void AddGroupFields(
        const FieldSection& Section,
        const core::TypeDescriptor& Type,
        const void* Instance,
        std::string_view Group,
        const FieldSections& Sections
    );
    void AddField(const FieldSection& Section, const core::FieldDescriptor& Field, const void* Instance);
    void AddButton(FieldOwnerKind OwnerKind, std::string_view Owner, FieldButton Button, std::string Label);

    // Lets the rows from First on go back to StartValues, the JSON of their owner before anyone changed it.
    void OfferReset(usize First, const core::Json& StartValues);
    // Keeps the rows that match Search (MatchesSearch): a section or group whose name matches keeps all its rows, any
    // other keeps its matching rows and its header only if one is left. An empty Search keeps everything.
    void KeepMatching(std::string_view Search);
    // Gives each row its key (EditorFieldItem::Key); needed once all rows are in.
    void WriteKeys();

    [[nodiscard]] const FieldRowSource* Find(const ui::UiRequestedAction& Action) const;
};

// Only fields a save keeps get a row: a transient or read-only one holds what the running game computes.
[[nodiscard]] bool IsShownField(const core::FieldDescriptor& Field);

// A row file of engine://editor/ui/field_rows/, for EditorFieldItem::Template.
// The height of the row files (engine://editor/ui/field_rows/).
inline constexpr f32 FieldRowPixels = 24.0f;
[[nodiscard]] std::string FieldRowFile(std::string_view Kind);

// Three digits are finer than a pointer can aim, and keep saved numbers short.
[[nodiscard]] f64 KeepThreeDigits(f64 Value);

// A C++ name as people read it: "SkyYawDeg" is "Sky Yaw Deg".
[[nodiscard]] std::string SpaceWords(std::string_view Name);

// A number's name as people read it, and the unit its last word gives: "BaseHeightM" is "Base Height" in "m".
struct NameAndUnit {
    std::string Name;
    std::string Unit;
};
[[nodiscard]] NameAndUnit SplitUnit(std::string_view CppName);

// The shortest text that reads back as the same f32 (0.05, not 0.0500000007).
[[nodiscard]] std::string ShowNumber(f32 Value);
[[nodiscard]] std::optional<f64> ParseNumber(std::string_view Text);

// True when Text contains Search, ignoring ASCII case; an empty Search matches everything.
[[nodiscard]] bool MatchesSearch(std::string_view Text, std::string_view Search);

// The value at a row's place in its owner's JSON; null when there is none.
[[nodiscard]] core::Json ReadAtPath(const core::Json& Values, const std::vector<std::string>& Path);
// The tuning_patch fields that set the value at Path to Value; Live is the tuning's JSON now.
[[nodiscard]] core::Json MakeTuningPatch(
    const core::Json& Live,
    const std::vector<std::string>& Path,
    core::Json Value
);

// The box of one number of a vector.
[[nodiscard]] bool IsAxisAction(core::StringId Action) noexcept;

// A number's name, or the bar before one number of a vector, dragged sideways.
[[nodiscard]] bool IsNumberDrag(core::StringId Action) noexcept;

// The field's value after a drag that began at Start; nothing for a field that is no number.
[[nodiscard]] std::optional<core::Json> ReadNumberDrag(
    const core::FieldDescriptor& Field,
    const core::Json& Start,
    const ui::UiRequestedAction& Action
);
// After with null for every number it shares with Before, which entity_patch reads as "as it is".
[[nodiscard]] core::Json KeepOtherNumbers(const core::Json& Before, core::Json After);
// Why a typed value was not taken as it stands; Low, High and Names are the {low}, {high} and {names} of the text
// of Key.
struct ValueNotice {
    std::string_view Key;
    f64 Low = 0.0;
    f64 High = 0.0;
    std::string Names;
};
[[nodiscard]] ValueNotice CheckTypedValue(const FieldRowSource& Row, const ui::UiRequestedAction& Action);
// The field's new value that Action asks for, or nothing: a text field applies its text when editing ends, and text
// that is not a value of the field's kind is ignored.
[[nodiscard]] std::optional<core::Json> ReadFieldEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action);

}  // namespace plana::editor
