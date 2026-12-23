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
            Textures.push_back(File.substr(0, File.size() - std::string_view(".png").size()));
        }
    }
    return Textures;
}

}  // namespace

bool EditorSession::ImplState::ReadOpenEffect() {
    const std::string Path = RuntimePtr->FindOpenParticleEffect();
    if (Path != EffectPath) {
        EffectPath = Path;
        SelectedEmitter.clear();
        Particles.Close();
    }
    if (Path.empty()) {
        return false;
    }
    core::Result<runtime::ParticleEffectState> State = RuntimePtr->GetParticleEffectEdits().Read(Path);
    if (!State) {
        return false;
    }
    if (!Particles.IsOpen()) {
        Particles.Open(
            runtime::ParticleEffectEdits::DescribeValues(),
            ListParticleTextures(std::as_const(*RuntimePtr).GetVfs())
        );
    }
    Effect = runtime::ParticleEffectEdits::KeyByName(State->Root);
    HiddenEmitters = std::move(State->HiddenEmitters);
    EffectUnsaved = State->Unsaved;
    if (!SelectedEmitter.empty() && !Effect["emitters"].Contains(SelectedEmitter)) {
        SelectedEmitter.clear();
    }
    return true;
}

void EditorSession::ImplState::UpdateEmitterRows() {
    EditorShellResource& State = Shell.GetResource();
    State.Entities.clear();
    for (const core::Json& Ordered : Effect["emitter_order"].Elements()) {
        const std::string Name = Ordered.IsString() ? *Ordered.AsString() : std::string();
        if (!MatchesSearch(Name, OutlinerSearch)) {
            continue;
        }
        State.Entities.push_back(
            EditorEntityItem{
                .Name = Name,
                .Text = Name,
                .Style = Name == SelectedEmitter ? "editor_selected" : "row",
                .VisibilityIcon =
                    std::ranges::contains(HiddenEmitters, Name) ? "editor.icon.eye_off" : "editor.icon.eye",
            }
        );
    }
    State.OutlinerCount = std::format(
        "{}  ·  {} emitters",
        std::string_view(EffectPath).substr(EffectPath.find_last_of('/') + 1u),
        Effect["emitter_order"].Size()
    );
}

void EditorSession::ImplState::UpdateEffectRows() {
    EditorShellResource& State = Shell.GetResource();
    InspectorRows = FieldRows{};
    State.InspectorCanAdd = false;
    State.InspectorCanOpenPrefab = false;
    State.InspectorTitle = std::string(std::string_view(EffectPath).substr(EffectPath.find_last_of('/') + 1u));
    State.InspectorNote = EffectUnsaved ? "Particle effect  ·  not saved yet" : "Particle effect";
    InspectorRows.AddButton(FieldOwnerKind::Particle, {}, FieldButton::Play, "Play from the start");
    const agent::SceneRecorder& Recorder = Commands->GetRecorder();
    InspectorRows.AddButton(
        FieldOwnerKind::Particle,
        {},
        FieldButton::Record,
        Recorder.GetPhase() == agent::SceneRecorderPhase::Idle
            ? std::format("Record {} seconds", EffectRecordingSec)
            : std::format("Recording... {:.0f}%", Recorder.GetProgress() * 100.0f)
    );
    InspectorRows.AddButton(FieldOwnerKind::Particle, {}, FieldButton::Add, "Add an emitter");
    if (EffectUnsaved) {
        InspectorRows.AddButton(FieldOwnerKind::Particle, {}, FieldButton::Reset, "Reset to the file");
    }
    Particles.AddRows(Effect, SelectedEmitter, Sections, InspectorRows);
    InspectorRows.KeepMatching(DetailsSearch);
    DrawValuePreviews("details", InspectorRows, Shell);
    State.InspectorRows = std::move(InspectorRows.Items);
}

void EditorSession::ImplState::PatchEffect(core::Json Patch) {
    RunAsPerson("particle_patch", {{"path", EffectPath}, {"patch", std::move(Patch)}});
}

void EditorSession::ImplState::RunEffectButton(const FieldRowSource& Row) {
    switch (Row.Button) {
        case FieldButton::Save:
            SaveSceneAndModifiedTuning();
            return;
        case FieldButton::Reset:
            RunAsPerson("particle_reset", {{"path", EffectPath}});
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
                PatchEffect(ParticlePanel::MakeNewEmitter(Effect).Patch);
            } else {
                SelectedEmitter = Row.Owner;
                OpenDialog(EditorDialog::AddComponent);
            }
            return;
    }
}

void EditorSession::ImplState::RecordEffect() {
    agent::SceneRecording Wanted;
    Wanted.FrameCount = EffectRecordingSec * Wanted.FramesPerSec;
    StartRecording(std::move(Wanted));
}

std::vector<EditorSession::ImplState::DialogChoice> EditorSession::ImplState::ListEffectAdditions() {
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
    if (!SelectedEmitter.empty()) {
        for (ParticlePanel::Addition& Addition : Particles.ListAdditions(Effect, SelectedEmitter)) {
            Offer(std::move(Addition));
        }
    }
    Offer(ParticlePanel::MakeNewEmitter(Effect));
    return Choices;
}

std::vector<std::string> EditorSession::ImplState::ListShownEmitters() const {
    std::vector<std::string> Shown;
    for (const auto& [Name, Unused] : Effect["emitters"].Members()) {
        if (!std::ranges::contains(HiddenEmitters, Name)) {
            Shown.push_back(Name);
        }
    }
    return Shown;
}

void EditorSession::ImplState::ShowOnlyEmitters(const std::vector<std::string>& Names) {
    if (Names.empty()) {
        StatusBanner = "At least one emitter stays shown";
        return;
    }
    RunAsPerson("particle_play", {{"path", EffectPath}, {"only_emitters", Names}});
}

void EditorSession::ImplState::ToggleEmitter(const std::string& Name) {
    std::vector<std::string> Shown = ListShownEmitters();
    if (std::erase(Shown, Name) == 0u) {
        Shown.push_back(Name);
    }
    ShowOnlyEmitters(Shown);
}

}  // namespace plana::editor
