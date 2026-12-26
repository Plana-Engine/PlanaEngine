#include "EditorPreferences.h"

#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/editor/EditorApp.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"

namespace plana::editor {

namespace {

constexpr std::string_view IdleEngineExitKey = "IdleEngineExitMinutes";

}  // namespace

core::Result<EditorPreferences> ReadEditorPreferences(const std::filesystem::path& File) {
    EditorPreferences Preferences;
    std::error_code Error;
    if (!std::filesystem::exists(File, Error)) {
        return Preferences;
    }
    const core::Result<std::vector<u8>> Bytes = platform::ReadFileBytes(File);
    if (!Bytes) {
        return core::Fail(Bytes.error());
    }
    const core::Result<core::Json> Parsed = core::Json::Parse(std::string(Bytes->begin(), Bytes->end()));
    if (!Parsed) {
        return core::Fail(Parsed.error().WithContext(platform::PathToUtf8(File) + " is not valid JSON"));
    }
    if (!Parsed->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, platform::PathToUtf8(File) + " is not a JSON object");
    }
    core::JsonObjectReader Reader(*Parsed, platform::PathToUtf8(File));
    const core::Json* const Shortcuts = Reader.Find("Shortcuts");
    const core::Json* const Minutes = Reader.Find(IdleEngineExitKey);
    Reader.Read("Language", Preferences.Language);
    if (const core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(Read.error());
    }
    if (Shortcuts != nullptr && Shortcuts->IsObject()) {
        Preferences.Keys.FromJson(*Shortcuts);
    }
    if (Minutes != nullptr) {
        const std::optional<u32> Read = Minutes->AsU32();
        if (Minutes->IsNull() || (Read.has_value() && *Read > 0u)) {
            Preferences.IdleEngineExitMinutes = Read;
        }
    }
    return Preferences;
}

core::Result<void> WriteEditorPreferences(const std::filesystem::path& File, const EditorPreferences& Preferences) {
    core::Json Saved = core::Json::MakeObject();
    Saved["Shortcuts"] = Preferences.Keys.ToJson();
    if (!Preferences.Language.empty()) {
        Saved["Language"] = Preferences.Language;
    }
    if (Preferences.IdleEngineExitMinutes != EditorPreferences{}.IdleEngineExitMinutes) {
        Saved[IdleEngineExitKey] = Preferences.IdleEngineExitMinutes.has_value()
            ? core::Json(*Preferences.IdleEngineExitMinutes)
            : core::Json(nullptr);
    }
    const std::string Text = core::ToCanonicalJsonText(Saved);
    std::error_code Error;
    std::filesystem::create_directories(File.parent_path(), Error);
    return platform::WriteFileAtomic(File, std::vector<u8>(Text.begin(), Text.end()));
}

std::string GetDefaultPreferencesFile() {
    const std::string UserData = platform::VirtualFileSystem::GetUserDataDirectory("plana");
    return UserData.empty() ? std::string()
                            : platform::PathToUtf8(platform::Utf8ToPath(UserData) / "editor_preferences.json");
}

}  // namespace plana::editor
