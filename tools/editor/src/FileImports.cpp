#include "FileImports.h"

#include <algorithm>
#include <filesystem>
#include <format>
#include <iterator>
#include <set>
#include <system_error>
#include <utility>

#include "EditorSessionState.h"
#include "FilePathText.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"

namespace plana::editor {

namespace {

[[nodiscard]] std::string FolderOf(std::string_view Target) {
    return std::string(Target.substr(0, Target.rfind('/') + 1u));
}

// A bare name goes into the folder of the file's kind.
[[nodiscard]] std::string CompleteTarget(std::string_view Typed, const std::string& SourcePath) {
    std::string Target(core::TrimAscii(Typed));
    const std::optional<agent::AssetImportKind> Kind = FileImports::FindKind(SourcePath);
    if (Target.contains("://") || !Kind.has_value()) {
        return Target;
    }
    return Target.contains('/') ? std::format("game://{}", Target)
                                : FolderOf(agent::MakeDefaultImportTarget(SourcePath, *Kind)) + Target;
}

}  // namespace

std::optional<agent::AssetImportKind> FileImports::FindKind(std::string_view SourcePath) {
    return agent::FindAssetImportKind(platform::PathToUtf8(platform::Utf8ToPath(SourcePath).extension()));
}

void FileImports::Add(std::vector<std::string> Files) {
    Waiting.insert(Waiting.end(), std::make_move_iterator(Files.begin()), std::make_move_iterator(Files.end()));
    std::set<std::filesystem::path> Companions;
    for (const std::string& File : Waiting) {
        const std::filesystem::path Path = platform::Utf8ToPath(File);
        if (core::ToLowerAscii(platform::PathToUtf8(Path.extension())) != ".gltf") {
            continue;
        }
        if (const core::Result<std::vector<std::string>> Named = agent::ListGltfCompanions(Path)) {
            for (const std::string& Name : *Named) {
                Companions.insert((Path.parent_path() / platform::Utf8ToPath(Name)).lexically_normal());
            }
        }
    }
    std::erase_if(Waiting, [&Companions](const std::string& File) {
        return Companions.contains(platform::Utf8ToPath(File).lexically_normal());
    });
}

void FileImports::DropFront() {
    Waiting.pop_front();
    ImportsAll = ImportsAll && !Waiting.empty();
}

bool FileImports::HasGame() const {
    return !Editor.RuntimePtr->GetVfs().ResolveMountedWritePath("game://models").empty();
}

bool FileImports::IsInGame(const std::string& SourcePath) const {
    return FindContentPath(Editor.RuntimePtr->GetVfs(), SourcePath).starts_with("game://");
}

std::string FileImports::MakeTarget(const std::string& SourcePath) const {
    const std::optional<agent::AssetImportKind> Kind = FindKind(SourcePath);
    if (!Kind.has_value()) {
        return {};
    }
    const std::string Usual = agent::MakeDefaultImportTarget(SourcePath, *Kind);
    const auto Folder = Folders.find(*Kind);
    const std::string Wanted =
        Folder != Folders.end() ? Folder->second + Usual.substr(Usual.rfind('/') + 1u) : Usual;
    if (!Wanted.ends_with("/imported")) {
        return Wanted;
    }
    // A name without Latin letters says nothing about the file, so it never means to replace one.
    std::string Free = Wanted;
    for (u32 Number = 2; Editor.RuntimePtr->GetVfs().Exists(agent::MakeImportedAssetPath(SourcePath, Free));
         ++Number) {
        Free = std::format("{}_{}", Wanted, Number);
    }
    return Free;
}

bool FileImports::ReplacesFile() const {
    const std::string& Source = GetFront();
    return !IsInGame(Source) &&
        Editor.RuntimePtr->GetVfs().Exists(
            agent::MakeImportedAssetPath(Source, CompleteTarget(Dialog.Text, Source))
        );
}

void FileImports::AskAboutFront() {
    Dialog.Text = MakeTarget(GetFront());
    if (ImportsAll && CanConfirm() && !ReplacesFile()) {
        Confirm();
    } else {
        Dialog.EditText();
    }
}

bool FileImports::CanConfirm() const {
    return !Running.has_value() && !Waiting.empty() && FindKind(GetFront()).has_value() && HasGame();
}

void FileImports::Confirm() {
    const std::string& Source = GetFront();
    const std::optional<agent::AssetImportKind> Kind = FindKind(Source);
    if (!CanConfirm() || !Kind.has_value()) {
        return;
    }
    Dialog.Error.clear();
    Dialog.Text = CompleteTarget(Dialog.Text, Source);
    ImportsAll = Waiting.size() > 1u;
    core::Result<agent::AssetImport> Started = agent::AssetImport::Start(
        *Editor.RuntimePtr,
        // The dialog said so when a file of that name is there.
        {.SourcePath = Source, .Target = Dialog.Text, .Replace = ReplacesFile()}
    );
    if (!Started) {
        Dialog.Error = std::move(Started).error().Message;
        return;
    }
    if (!IsInGame(Source)) {
        Folders.insert_or_assign(*Kind, FolderOf(Dialog.Text));
    }
    Running.emplace(*std::move(Started));
}

void FileImports::Update() {
    if (!Running.has_value()) {
        return;
    }
    const std::optional<core::Result<core::Json>> Done = Running->TryFinish();
    if (!Done.has_value()) {
        return;
    }
    Running.reset();
    if (!*Done) {
        Dialog.Error = Done->error().Message;
        return;
    }
    const core::Json& Imported = **Done;
    const std::string Asset = Imported.StringOr("asset");
    const std::string Prefab = Imported.StringOr("prefab");
    Editor.ShowStatus(
        Prefab.empty()
            ? Editor.Translate("editor.status.imported", {{"path", Asset}})
            : Editor.Translate("editor.status.imported_prefab", {{"path", Asset}, {"prefab", Prefab}})
    );
    DropFront();
    Dialog.Kind = EditorDialog::None;
}

void FileImports::SkipFront() {
    Running.reset();
    DropFront();
    Dialog.Kind = EditorDialog::None;
}

void FileImports::CancelAll() {
    Running.reset();
    Waiting.clear();
    ImportsAll = false;
    Dialog.Kind = EditorDialog::None;
}

void FileImports::Describe(EditorDialogResource& State) const {
    const std::string& Source = GetFront();
    const auto Line = [&State](std::string Text, std::string Style = "editor_body") {
        State.Lines.push_back(EditorReportItem{.Label = std::move(Text), .Style = std::move(Style)});
    };
    State.Hint = "editor.dialog.import_hint";
    State.Title = Editor.Translate("editor.dialog.import_asset");
    State.ShowConfirm = CanConfirm() || Running.has_value();
    State.ConfirmDisabled = Dialog.Text.empty() || Running.has_value();
    State.Confirm = Editor.Translate(Waiting.size() > 1u ? "editor.dialog.import_all" : "editor.dialog.import");
    Line(platform::PathToUtf8(platform::Utf8ToPath(Source).filename()));
    const std::optional<agent::AssetImportKind> Kind = FindKind(Source);
    if (!Kind.has_value()) {
        Line(
            agent::ExplainRefusedImport(platform::PathToUtf8(platform::Utf8ToPath(Source).extension())),
            "editor_error"
        );
    } else if (!HasGame()) {
        Line(Editor.Translate("editor.dialog.import_needs_game"), "editor_error");
    } else if (IsInGame(Source)) {
        Line(Editor.Translate("editor.dialog.import_in_game"));
    } else {
        Line(Editor.Translate(
            "editor.dialog.import_to",
            {{"kind", agent::AssetImportKindName(*Kind)}, {"path", "game://<folder>/<name>"}}
        ));
        State.ShowField = true;
        if (*Kind == agent::AssetImportKind::Model) {
            Line(
                Editor.Translate("editor.dialog.import_prefab_note", {{"folder", "game://prefabs/"}}),
                "editor_muted"
            );
        }
        if (!Running.has_value() && ReplacesFile()) {
            Line(Editor.Translate("editor.dialog.import_replaces"), "editor_question");
            State.Confirm = Editor.Translate("editor.dialog.replace");
        }
    }
    if (Running.has_value()) {
        Line(Editor.Translate("editor.dialog.importing"), "editor_question");
    } else if (!Dialog.Error.empty()) {
        Line(Dialog.Error, "editor_error");
    }
    if (Waiting.size() > 1u) {
        Line(Editor.Translate("editor.dialog.import_more", {{"count", Waiting.size() - 1u}}), "editor_muted");
        State.ShowDiscard = true;
        State.Discard = "editor.dialog.import_skip";
        State.Cancel = "editor.dialog.import_cancel_all";
    }
}

}  // namespace plana::editor
