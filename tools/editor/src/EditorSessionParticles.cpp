#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "EntityRows.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

namespace {

constexpr u32 EffectRecordingSec = 3;

// The cooked paths of the images in the particle texture folders.
[[nodiscard]] std::vector<std::string> ListParticleTextures(const platform::VirtualFileSystem& Vfs) {
    std::vector<std::string> Textures;
    for (const std::string_view Folder : {"game://particles/textures", "engine://particles/textures"}) {
        for (const std::string& File : Vfs.ListFiles(Folder, ".png", true)) {
            Textures.push_back(File);
        }
    }
    return Textures;
}

// What an emitter had and its new renderer cannot take.
[[nodiscard]] std::string ListLostWithRenderer(const core::Json& Before, const core::Json& Now) {
    std::string Names;
    for (const auto& [Emitter, Had] : Before.Members()) {
        const core::Json& Has = Now[Emitter];
        if (!Has.IsObject() || Had["render"]["type"] == Has["render"]["type"]) {
            continue;
        }
        for (const std::string_view List : {"render", "init", "update"}) {
            for (const auto& [Name, Unused] : Had[List].Members()) {
                if (!Has[List].Contains(Name)) {
                    Names += (Names.empty() ? "" : ", ") + Name;
                }
            }
        }
    }
    return Names;
}

}  // namespace

void EditorSession::ImplState::ReadOpenEffect() {
    const std::string Path = Editor.RuntimePtr->FindOpenParticleEffect();
    if (Path != Effect.Path) {
        Effect = OpenParticleEffect{.Path = Path};
        Particles.Close();
    }
    if (Path.empty()) {
        return;
    }
    core::Result<runtime::ParticleEffectState> State = Editor.RuntimePtr->GetParticleEffectEdits().Read(Path);
    if (!State) {
        Effect.Problem = State.error().Message;
        return;
    }
    Effect.Problem.clear();
    if (!Particles.IsOpen()) {
        Particles.Open(
            runtime::ParticleEffectEdits::DescribeValues(),
            ListParticleTextures(std::as_const(*Editor.RuntimePtr).GetVfs())
        );
    }
    Effect.Root = runtime::ParticleEffectEdits::KeyByName(State->Root);
    Effect.HiddenEmitters = std::move(State->HiddenEmitters);
    Effect.Unsaved = State->Unsaved;
    if (!Effect.SelectedEmitter.empty() && !Effect.Root["emitters"].Contains(Effect.SelectedEmitter)) {
        Effect.SelectedEmitter.clear();
    }
}

void EditorSession::ImplState::UpdateEffectRows() {
    constexpr u64 FramesPerTextureCheck = 120;
    if (BuiltFrames % FramesPerTextureCheck == 0u) {
        Particles.OfferTextures(ListParticleTextures(std::as_const(*Editor.RuntimePtr).GetVfs()));
    }
    auto& State = Editor.Shell.GetResource<EditorDetailsResource>();
    FieldRows Shown;
    State.CanAdd = false;
    State.CanOpenPrefab = false;
    State.Title = std::string(FileName(Effect.Path));
    if (!Effect.Problem.empty()) {
        State.Note = Effect.Problem;
        return;
    }
    State.Note = Editor.Translate(Effect.Unsaved ? "editor.effect.unsaved_note" : "editor.asset.particle");
    Shown.AddButton(FieldOwnerKind::Particle, {}, FieldButton::Play, Editor.Translate("editor.effect.play"));
    const agent::SceneRecorder& Recorder = Editor.Commands->GetRecorder();
    Shown.AddButton(
        FieldOwnerKind::Particle,
        {},
        FieldButton::Record,
        Recorder.GetPhase() == agent::SceneRecorderPhase::Idle
            ? Editor.Translate("editor.effect.record", {{"seconds", EffectRecordingSec}})
            : Editor.Translate(
                  "editor.effect.recording",
                  {{"percent", std::format("{:.0f}", Recorder.GetProgress() * 100.0f)}}
              )
    );
    Shown.AddButton(FieldOwnerKind::Particle, {}, FieldButton::Add, Editor.Translate("editor.effect.add_emitter"));
    if (Effect.Unsaved) {
        Shown.AddButton(FieldOwnerKind::Particle, {}, FieldButton::Reset, Editor.Translate("editor.effect.reset"));
    }
    Particles.AddRows(Effect.Root, Effect.SelectedEmitter, Details.GetSections(), Shown);
    Details.ShowRows(std::move(Shown));
}

void EditorSession::ImplState::PatchEffect(core::Json Patch) {
    const core::Json Before = Effect.Root["emitters"];
    if (!Editor.InvokeAsPerson("particle_patch", {{"path", Effect.Path}, {"patch", std::move(Patch)}})) {
        return;
    }
    ReadOpenEffect();
    if (const std::string Lost = ListLostWithRenderer(Before, Effect.Root["emitters"]); !Lost.empty()) {
        Editor.ShowStatus(Editor.Translate(
            "editor.effect.lost_with_renderer",
            {{"names", Lost}, {"keys", Editor.DescribeKey(ShortcutCommand::Undo)}}
        ));
    }
}

void EditorSession::ImplState::RunEffectButton(const FieldRowSource& Row) {
    switch (Row.Button) {
        case FieldButton::Save:
            SaveAll();
            return;
        case FieldButton::Reset:
            Editor.RunAsPerson("particle_reset", {{"path", Effect.Path}});
            return;
        case FieldButton::Play:
            ShowOnlyEmitters(ListShownEmitters());
            SetPaused(false);
            return;
        case FieldButton::Record:
            RecordEffect();
            return;
        case FieldButton::Add:
            if (Row.Owner.empty()) {
                AddEmitter();
            } else {
                Effect.SelectedEmitter = Row.Owner;
                OpenDialog(EditorDialog::AddComponent);
            }
            return;
        case FieldButton::Pick:
            return;  // only a humanoid bone has it
    }
}

void EditorSession::ImplState::RecordEffect() {
    agent::SceneRecording Wanted;
    Wanted.FrameCount = EffectRecordingSec * Wanted.FramesPerSec;
    StartRecording(std::move(Wanted));
}

std::vector<DialogChoice> EditorSession::ImplState::ListEffectAdditions() {
    std::vector<DialogChoice> Choices;
    const auto Offer = [&](ParticlePanel::Addition Addition) {
        Choices.push_back(
            DialogChoice{
                .Label = std::move(Addition.Label),
                .Detail = std::move(Addition.Detail),
                .Run = [this, Patch = std::move(Addition.Patch)] {
                    PatchEffect(Patch);
                },
            }
        );
    };
    if (!Effect.SelectedEmitter.empty()) {
        for (ParticlePanel::Addition& Addition : Particles.ListAdditions(Effect.Root, Effect.SelectedEmitter)) {
            Offer(std::move(Addition));
        }
    }
    Choices.push_back(
        DialogChoice{
            .Label = Editor.Translate("editor.effect.new_emitter"),
            .Detail = ParticlePanel::MakeNewEmitter(Effect.Root).Detail,
            .Run = [this] {
                AddEmitter();
            },
        }
    );
    return Choices;
}

void EditorSession::ImplState::AddEmitter(std::string_view CopyOf) {
    const ParticlePanel::Addition Added = ParticlePanel::MakeNewEmitter(Effect.Root, CopyOf);
    if (Editor.InvokeAsPerson("particle_patch", {{"path", Effect.Path}, {"patch", Added.Patch}})) {
        ReadOpenEffect();
        Effect.SelectedEmitter = Added.Detail;
        Editor.ShowStatus(Editor.Translate("editor.status.added", {{"name", Added.Detail}}));
    }
}

void EditorSession::ImplState::DeleteEmitter() {
    const std::string Name = Effect.SelectedEmitter;
    PatchEffect(ParticlePanel::MakeRemoval(ParticleValuePlace{.Emitter = Name}));
    if (!Effect.Root["emitters"].Contains(Name)) {
        Editor.ShowStatus(Editor.Translate(
            "editor.status.deleted",
            {{"name", Name}, {"keys", Editor.DescribeKey(ShortcutCommand::Undo)}}
        ));
    }
}

core::Result<void> EditorSession::ImplState::RenameEmitter(const std::string& NewName) {
    const std::string Name = Effect.SelectedEmitter;
    const core::Json Patch{{"emitters", {{Name, {{"name", NewName}}}}}};
    if (const core::Result<core::Json> Renamed =
            Editor.InvokeAsPerson("particle_patch", {{"path", Effect.Path}, {"patch", Patch}});
        !Renamed) {
        return core::Fail(Renamed.error());
    }
    ReadOpenEffect();
    Effect.SelectedEmitter = NewName;
    return {};
}

void EditorSession::ImplState::MakeParticleEffect(const std::string& Path) {
    if (const core::Result<core::Json> Made = Editor.InvokeAsPerson("particle_create", {{"path", Path}}); !Made) {
        KeepDialog(EditorDialog::NewParticleEffect, Made.error().Message);
        return;
    }
    Editor.ShowStatus(Editor.Translate("editor.status.created", {{"name", Path}}));
    ContentBrowser->OpenFileWindow(Path);
}

std::vector<std::string> EditorSession::ImplState::ListShownEmitters() const {
    std::vector<std::string> Shown;
    for (const auto& [Name, Unused] : Effect.Root["emitters"].Members()) {
        if (!std::ranges::contains(Effect.HiddenEmitters, Name)) {
            Shown.push_back(Name);
        }
    }
    return Shown;
}

void EditorSession::ImplState::ShowOnlyEmitters(const std::vector<std::string>& Names) {
    if (Names.empty()) {
        Editor.ShowStatus(Editor.Translate("editor.effect.one_emitter"));
        return;
    }
    Editor.RunAsPerson("particle_play", {{"path", Effect.Path}, {"only_emitters", Names}});
}

void EditorSession::ImplState::ToggleEmitter(const std::string& Name) {
    std::vector<std::string> Shown = ListShownEmitters();
    if (std::erase(Shown, Name) == 0u) {
        Shown.push_back(Name);
    }
    ShowOnlyEmitters(Shown);
}

}  // namespace plana::editor
