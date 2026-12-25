#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorSessionState.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"

namespace plana::editor {

namespace {

constexpr u32 EffectRecordingSec = 3;

// The cooked paths of the images in the particle texture folders.
[[nodiscard]] std::vector<std::string> ListParticleTextures(const platform::VirtualFileSystem& Vfs) {
    std::vector<std::string> Textures;
    for (const std::string_view Folder : {"game://particles/textures", "engine://particles/textures"}) {
        for (const std::string& File : Vfs.ListFiles(Folder, ".png", true)) {
            Textures.push_back(File.substr(0, File.size() - std::string_view(".png").size()));
        }
    }
    return Textures;
}

}  // namespace

bool EditorSession::ImplState::ReadOpenEffect() {
    const std::string Path = Editor.RuntimePtr->FindOpenParticleEffect();
    if (Path != Effect.Path) {
        Effect = OpenParticleEffect{.Path = Path};
        Particles.Close();
    }
    if (Path.empty()) {
        return false;
    }
    core::Result<runtime::ParticleEffectState> State = Editor.RuntimePtr->ReadParticleEffect(Path);
    if (!State) {
        Effect.Problem = State.error().Message;
        return true;
    }
    Effect.Problem.clear();
    if (!Particles.IsOpen()) {
        Particles.Open(
            runtime::Runtime::DescribeParticleEffectValues(),
            ListParticleTextures(std::as_const(*Editor.RuntimePtr).GetVfs())
        );
    }
    Effect.Root = runtime::Runtime::KeyParticleEffectByName(State->Root);
    Effect.HiddenEmitters = std::move(State->HiddenEmitters);
    Effect.Unsaved = State->Unsaved;
    if (!Effect.SelectedEmitter.empty() && !Effect.Root["emitters"].Contains(Effect.SelectedEmitter)) {
        Effect.SelectedEmitter.clear();
    }
    return true;
}

void EditorSession::ImplState::UpdateEffectRows() {
    auto& State = Editor.Shell.GetResource<EditorDetailsResource>();
    FieldRows Shown;
    State.CanAdd = false;
    State.CanOpenPrefab = false;
    State.Title = std::string(std::string_view(Effect.Path).substr(Effect.Path.find_last_of('/') + 1u));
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
    Editor.RunAsPerson("particle_patch", {{"path", Effect.Path}, {"patch", std::move(Patch)}});
}

void EditorSession::ImplState::RunEffectButton(const FieldRowSource& Row) {
    switch (Row.Button) {
        case FieldButton::Save:
            SaveSceneAndModifiedTuning();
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
                PatchEffect(ParticlePanel::MakeNewEmitter(Effect.Root).Patch);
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
    ParticlePanel::Addition NewEmitter = ParticlePanel::MakeNewEmitter(Effect.Root);
    NewEmitter.Label = Editor.Translate("editor.effect.new_emitter");
    Offer(std::move(NewEmitter));
    return Choices;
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
        Editor.StatusBanner = Editor.Translate("editor.effect.one_emitter");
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
