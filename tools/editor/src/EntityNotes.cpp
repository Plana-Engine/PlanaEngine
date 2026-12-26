#include "EntityNotes.h"

#include <algorithm>
#include <format>
#include <initializer_list>
#include <string_view>
#include <utility>

#include "EditorContext.h"
#include "EntityRows.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Reflection.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsTypes.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/DrawnSun.h"

namespace plana::editor {

namespace {

class NoteList {
public:
    NoteList(const EditorContext& InEditor, world::EntityId InEntity)
        : Editor(InEditor)
        , Entity(InEntity)
        , World(InEditor.RuntimePtr->GetWorld()) {}

    [[nodiscard]] std::vector<std::string> Take() && {
        AddUsedInstead();
        AddRuledOutValues();
        AddUndrawnModel();
        AddMissingFiles();
        return std::move(Notes);
    }

private:
    void Add(std::string_view Key, std::initializer_list<std::pair<std::string_view, core::Json>> Args = {}) {
        Notes.push_back(Editor.Translate(Key, Args));
    }

    void AddOther(world::EntityId Used, std::string_view Key) {
        if (World.IsAlive(Used) && Used != Entity) {
            Add(Key, {{"name", EntityLabel(World, Used)}});
        }
    }

    void AddUsedInstead() {
        const auto* const Shown = World.TryGet<world::GlobalVisibilityComponent>(Entity);
        const bool Hidden = Shown != nullptr && !Shown->Visible;
        if (World.Has<world::DirectionalLightComponent>(Entity) && !Hidden) {
            AddOther(world::FindDrawnSun(World), "editor.note.other_sun");
        }
        if (World.Has<world::EnvironmentComponent>(Entity)) {
            AddOther(World.Find<world::EnvironmentComponent>(), "editor.note.other_environment");
            if (Hidden) {
                Add("editor.note.hidden_environment");
            }
        }
        if (World.Has<world::CameraComponent>(Entity)) {
            AddOther(world::ChooseActiveCamera(World).Entity, "editor.note.other_camera");
        }
    }

    void AddRuledOutValues() {
        if (const auto* const Lens = World.TryGet<world::ProjectionComponent>(Entity);
            Lens != nullptr && Lens->NearPlaneM >= Lens->FarPlaneM) {
            Add("editor.note.near_past_far");
        }
        if (const auto* const Spot = World.TryGet<world::SpotLightComponent>(Entity);
            Spot != nullptr && Spot->InnerConeDeg.Value > Spot->OuterConeDeg.Value) {
            Add("editor.note.inner_past_outer");
        }
        const auto* const Collider = World.TryGet<physics::ColliderComponent>(Entity);
        const auto& Layers = World.GetTuning<physics::PhysicsLayersTuningParams>().Layers;
        if (Collider != nullptr && !Collider->Layer.IsEmpty() && !Layers.contains(Collider->Layer)) {
            std::vector<std::string> Names;
            Names.reserve(Layers.size());
            for (const auto& [Name, Layer] : Layers) {
                Names.emplace_back(Name.GetText());
            }
            std::ranges::sort(Names);
            std::string Known;
            for (const std::string& Name : Names) {
                Known += (Known.empty() ? "" : ", ") + Name;
            }
            Add("editor.note.unknown_layer", {{"layer", Collider->Layer.GetText()}, {"known", Known}});
        }
    }

    void AddUndrawnModel() {
        const auto* const Mesh = World.TryGet<world::MeshComponent>(Entity);
        if (Mesh == nullptr || World.Has<anim::SkinnedMeshComponent>(Entity)) {
            return;
        }
        const asset::CookedModelEntry* const Model =
            Editor.RuntimePtr->GetAssetManager().FindCookedModel(Mesh->MeshAssetPath.GetPath());
        if (Model != nullptr && !Model->SkeletonLogicalPath.empty()) {
            Add("editor.note.needs_skinned_mesh");
        }
    }

    void AddMissingFiles() {
        for (const world::IComponentPool* const Pool : World.GetEntityComponentPools(Entity)) {
            const core::TypeDescriptor& Type = Pool->GetTypeDescriptor();
            const core::Json Values =
                Pool->SerializeEntityJson(Entity, core::FieldFilter::Editable).value_or(core::Json{});
            for (const core::FieldDescriptor& Field : Type.Fields) {
                const core::Json* const Value = Values.Find(Field.JsonKey);
                const std::string* const Path = Value != nullptr ? Value->AsString() : nullptr;
                if (Path != nullptr && Field.Kind == core::FieldKind::String && IsMissing(*Path)) {
                    Add("editor.note.missing_file",
                        {{"field", std::format("{}.{}", Type.Name, Field.JsonKey)}, {"path", *Path}});
                }
            }
        }
    }

    [[nodiscard]] bool IsMissing(const std::string& Path) const {
        if ((!Path.starts_with("engine://") && !Path.starts_with("game://")) || asset::IsBuiltinAssetPath(Path)) {
            return false;
        }
        const platform::VirtualFileSystem& Vfs = Editor.RuntimePtr->GetVfs();
        const asset::AssetManager& Assets = Editor.RuntimePtr->GetAssetManager();
        const std::optional<std::string> Cooked = Assets.FindCookedPath(Path);
        return !Vfs.Exists(Path) && Assets.FindCookedModel(Path) == nullptr &&
            !(Cooked.has_value() && Vfs.Exists(*Cooked));
    }

    const EditorContext& Editor;
    world::EntityId Entity;
    const world::World& World;
    std::vector<std::string> Notes;
};

}  // namespace

std::vector<std::string> ListEntityNotes(const EditorContext& Editor, world::EntityId Entity) {
    return NoteList(Editor, Entity).Take();
}

}  // namespace plana::editor
