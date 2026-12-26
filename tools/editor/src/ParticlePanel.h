#pragma once

// The Details rows of the particle effect that is open by itself. Emitters are sections and their modules groups, all
// made from the effect and the schema particle_inspect gives, so a new module needs no Editor code. An edit becomes a
// particle_patch, as an agent would send it.

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "FieldRows.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::editor {

class EditorShell;

// The particle effect open by itself, as particle_inspect shows it. Path is empty while something else is open.
struct OpenParticleEffect {
    std::string Path;
    // Why the file cannot be read now; the values below are the last ones that could.
    std::string Problem;
    core::Json Root;
    bool Unsaved = false;
    std::vector<std::string> HiddenEmitters;
    // Details shows only this emitter; empty shows all.
    std::string SelectedEmitter;

    [[nodiscard]] bool IsOpen() const noexcept {
        return !Path.empty();
    }
};

class ParticlePanel {
public:
    explicit ParticlePanel(const EditorShell& InShell)
        : Shell(InShell) {}

    // One thing that can be added to the effect.
    struct Addition {
        std::string Label;
        std::string Detail;
        core::Json Patch;
    };

    // Schema is particle_inspect's; Textures are the paths a texture value offers.
    void Open(const core::Json& Schema, const std::vector<std::string>& Textures);
    void OfferTextures(const std::vector<std::string>& Textures);
    [[nodiscard]] bool IsOpen() const noexcept {
        return !Sections.empty();
    }
    void Close();

    // Adds the rows of the effect's emitters, or of Only alone when it names one.
    void AddRows(const core::Json& Effect, std::string_view Only, const FieldSections& Shown, FieldRows& Rows) const;

    // What Row shows of the value it holds, which is all of it unless it is an effect's: a range as its two ends, a
    // color range's row as its own end, and curves and gradients as a list of [life, value] keys.
    [[nodiscard]] static core::Json ReadShown(const FieldRowSource& Row);
    // The new shown value that Action asks for on Row, or nothing.
    [[nodiscard]] std::optional<core::Json> ReadEdit(const FieldRowSource& Row, const ui::UiRequestedAction& Action);
    // The patch that makes Row show Shown, or Shown itself when Row is not an effect's.
    [[nodiscard]] static core::Json MakeEdit(const FieldRowSource& Row, core::Json Shown);
    // The patch that takes the emitter or module at Place away.
    [[nodiscard]] static core::Json MakeRemoval(const ParticleValuePlace& Place);
    // A slider without limits starts over at the next press.
    void EndDrag() {
        Drag.reset();
    }

    // The modules and render options the emitter does not have and its renderer can take.
    [[nodiscard]] std::vector<Addition> ListAdditions(const core::Json& Effect, std::string_view Emitter) const;
    [[nodiscard]] static Addition MakeNewEmitter(const core::Json& Effect, std::string_view CopyOf = {});

private:
    struct Value {
        core::FieldDescriptor Field;
        ParticleValueShape Shape = ParticleValueShape::Single;
        core::Json Default;
    };
    struct Section {
        std::vector<Value> Values;
        std::vector<std::string> Renderers;
    };
    struct ScaleDrag {
        FieldRowSource Row;
        f32 StartFraction = 0.0f;
        f32 Fraction = 0.0f;
        core::Json Start;
    };

    [[nodiscard]] static Section ReadSection(const core::Json& Schema);
    [[nodiscard]] f32 FindDragFraction(const FieldRowSource& Row) const;
    void AddSectionRows(
        const std::string& Name,
        const ParticleValuePlace& Place,
        const core::Json& Values,
        FieldRows& Rows
    ) const;
    void AddModuleRows(
        std::string_view List,
        const std::string& Emitter,
        const core::Json& Values,
        const FieldSections& Shown,
        FieldRows& Rows
    ) const;

    // By "<list>/<name>", such as "init/Size"; "emitter" and "spawn" alone.
    std::map<std::string, Section, std::less<>> Sections;
    std::optional<ScaleDrag> Drag;
    const EditorShell& Shell;
};

}  // namespace plana::editor
