#pragma once

#include <deque>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "DialogPanel.h"
#include "plana/agent/AssetImport.h"

namespace plana::editor {

struct EditorContext;

// The files dropped on the window or picked with File > Import..., and the Import dialog that asks about them.
class FileImports {
public:
    FileImports(EditorContext& InEditor, DialogPanel& InDialog)
        : Editor(InEditor)
        , Dialog(InDialog) {}

    // Files that come with a waiting .gltf are left out.
    void Add(std::vector<std::string> Files);
    [[nodiscard]] bool IsEmpty() const noexcept {
        return Waiting.empty();
    }
    [[nodiscard]] const std::string& GetFront() const {
        return Waiting.front();
    }
    void DropFront();

    // Asks about the front file, or takes it as it is after "Import All".
    void AskAboutFront();
    // Goes on with the import that runs.
    void Update();
    void Describe(EditorDialogResource& State) const;
    [[nodiscard]] bool CanConfirm() const;
    // Imports the front file as the dialog says and then the ones behind it, asking only where a file needs an answer.
    void Confirm();
    void SkipFront();
    // Stops the running import, which takes its files back, and forgets the waiting ones.
    void CancelAll();

    [[nodiscard]] static std::optional<agent::AssetImportKind> FindKind(std::string_view SourcePath);

private:
    [[nodiscard]] bool HasGame() const;
    // The file is in the open game's content already.
    [[nodiscard]] bool IsInGame(const std::string& SourcePath) const;
    [[nodiscard]] std::string MakeTarget(const std::string& SourcePath) const;
    [[nodiscard]] bool ReplacesFile() const;

    EditorContext& Editor;
    DialogPanel& Dialog;
    std::deque<std::string> Waiting;
    std::optional<agent::AssetImport> Running;
    bool ImportsAll = false;
    // Where the last file of a kind went; the next one is offered the same place.
    std::map<agent::AssetImportKind, std::string> Folders;
};

}  // namespace plana::editor
