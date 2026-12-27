#include "EntityLinkPicker.h"

#include <algorithm>
#include <format>
#include <string_view>
#include <utility>

#include "DialogPanel.h"
#include "EditorContext.h"
#include "EntityRows.h"
#include "EntitySelection.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

// The entity a link field's value names; an invalid uuid while it names none.
core::Uuid ReadLink(const core::Json& Value) {
    const std::string* const Text = Value.AsString();
    return Text != nullptr ? core::Uuid::Parse(*Text).value_or(core::Uuid{}) : core::Uuid{};
}

// The entities above it, outermost first, which tells entities of the same name apart.
std::string DescribePlace(const world::World& World, world::EntityId Entity) {
    std::string Place;
    for (world::EntityId Above = world::ParentOf(World, Entity); World.IsAlive(Above);
         Above = world::ParentOf(World, Above)) {
        Place = Place.empty() ? EntityLabel(World, Above) : std::format("{} / {}", EntityLabel(World, Above), Place);
    }
    return Place;
}

}  // namespace

void ShowEntityLinks(const EditorContext& Editor, FieldRows& Rows, usize First) {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    for (usize Index = First; Index < Rows.Items.size(); ++Index) {
        const FieldRowSource& Source = Rows.Sources[Index];
        if (Source.Kind != FieldRowKind::Field || Source.Field->Kind != core::FieldKind::EntityRef) {
            continue;
        }
        EditorFieldItem& Item = Rows.Items[Index];
        const core::Uuid Linked = ReadLink(Source.Current);
        const world::EntityId Target = World.FindEntityByUuid(Linked);
        if (World.IsAlive(Target)) {
            Item.Value = EntityLabel(World, Target);
        } else if (Linked.IsValid()) {
            Item.Value = Editor.Translate("editor.field.missing_entity");
            Item.ValueStyle = "editor_error";
        } else {
            Item.Value = Editor.Translate("editor.field.no_entity");
            Item.ValueStyle = "editor_muted";
        }
    }
}

void EntityLinkPicker::SetField(const std::vector<FieldRowSource>& Rows) {
    WaitsForClick = false;
    const FieldRowSource& Row = Rows.front();
    const std::string_view Name = Row.Field->Name;
    Field = LinkField{
        .Entities = {},
        .Component = Row.Owner,
        .Key = Row.Field->Name,
        .Label = SpaceWords(Name.substr(Name.find('.') + 1u)),
    };
    for (const FieldRowSource& Edited : Rows) {
        Field.Entities.push_back(Edited.Entity.value_or(core::Uuid{}));
        Field.Linked = Field.Linked || ReadLink(Edited.Current).IsValid();
    }
}

std::vector<DialogChoice> EntityLinkPicker::ListChoices() {
    const world::World& World = Editor.RuntimePtr->GetWorld();
    std::vector<DialogChoice> Choices;
    for (const world::EntityId Entity : World.GetAliveEntitiesSorted()) {
        if (World.IsSpawnedAtRuntime(Entity) || std::ranges::contains(Field.Entities, World.GetUuid(Entity))) {
            continue;
        }
        Choices.push_back(
            DialogChoice{
                .Label = EntityLabel(World, Entity),
                .Detail = DescribePlace(World, Entity),
                .Run = [this, Entity] {
                    Link(Entity);
                },
            }
        );
    }
    std::ranges::stable_sort(Choices, {}, &DialogChoice::Label);
    return Choices;
}

void EntityLinkPicker::Link(world::EntityId Target) {
    Write(Editor.RuntimePtr->GetWorld().GetUuid(Target).ToString());
}

void EntityLinkPicker::Unlink() {
    Write(nullptr);
}

void EntityLinkPicker::Write(core::Json Target) {
    WaitsForClick = false;
    core::Json Changed = core::Json::MakeObject();
    Changed[Field.Key] = std::move(Target);
    Editor.RunAsOneStep([&] {
        for (const core::Uuid& Entity : Field.Entities) {
            Editor.EditComponent(Entity, Field.Component, Changed);
        }
    });
}

}  // namespace plana::editor
