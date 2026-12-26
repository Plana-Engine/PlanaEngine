#pragma once

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"
#include "plana/ui/UiStyle.h"
#include "plana/world/EntityRef.h"
#include "plana/world/SystemScheduler.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::ui {

enum class UiStage : u8 {
    Focus = 0,
    Prepare = 1,
    Layout = 2,
    PostLayout = 3,
    Stack = 4,
};

[[nodiscard]] constexpr world::StageRules DescribeStage(UiStage Stage) noexcept {
    switch (Stage) {
        case UiStage::Focus:
        case UiStage::Prepare:
        case UiStage::Layout:
            return world::StageRules{.Clock = world::StageClock::Frame, .ChangesStructure = true};
        case UiStage::PostLayout:
        case UiStage::Stack:
            return world::StageRules{.Clock = world::StageClock::Frame, .ChangesStructure = false};
    }
    return world::StageRules{};
}

}  // namespace plana::ui

namespace plana::world {
extern template class BasicSystemScheduler<ui::UiStage>;
}  // namespace plana::world

namespace plana::ui {

using UiScheduler = world::BasicSystemScheduler<UiStage>;

struct UiTextArgs;

struct UiTime {
    static constexpr std::string_view ResourceName = "UiTime";

    f64 DeltaSec = 0.0;
    f64 ElapsedSec = 0.0;
    u64 Frame = 0;
};

struct UiViewport {
    static constexpr std::string_view ResourceName = "UiViewport";

    u32 WidthPixels = 0;
    u32 HeightPixels = 0;
};

struct UiWorldView {
    static constexpr std::string_view ResourceName = "UiWorldView";

    bool HasCamera = false;
    core::WorldPosition64 CameraPosition{};
    core::Mat4 CameraRelativeViewProjection{1.0f};
};

struct UiScale {
    static constexpr std::string_view ResourceName = "UiScale";

    f32 ReferenceWidthPixels = 1920.0f;
    f32 ReferenceHeightPixels = 1080.0f;
    f32 UserScale = 1.0f;
    f32 Factor = 1.0f;
};

struct UiSafeArea {
    static constexpr std::string_view ResourceName = "UiSafeArea";

    f32 LeftPixels = 0.0f;
    f32 TopPixels = 0.0f;
    f32 RightPixels = 0.0f;
    f32 BottomPixels = 0.0f;
};

enum class UiEditKey : u8 {
    // Types UiEdit::Text.
    Type,
    Backspace,
    Delete,
    Left,
    Right,
    Home,
    End,
    SelectAll,
    Copy,
    Cut,
    Paste,
    Undo,
    Redo,
    // Between the lines of a MultiLine field.
    Up,
    Down,
    NewLine,
    Submit,
    Cancel,
    // Goes on in the next text field, or in the one before with Extend.
    NextField,
};

struct UiEdit {
    UiEditKey Key = UiEditKey::Type;
    bool Extend = false;
    // Moves or erases to the end of the word.
    bool ByWord = false;

    std::string Text;

    bool operator==(const UiEdit&) const = default;
};

struct UiInput {
    static constexpr std::string_view ResourceName = "UiInput";

    bool PointerPresent = false;
    core::Vec2 PointerPixels{0.0f, 0.0f};
    bool PointerPressed = false;
    bool PointerDown = false;
    bool PointerReleased = false;
    bool PointerExtends = false;
    // The right button: opens the menu of the list row under the pointer.
    bool MenuPressed = false;
    // The window went behind another one: open menus close.
    bool FocusLost = false;
    f32 WheelSteps = 0.0f;
    bool UpPressed = false;
    bool DownPressed = false;
    bool LeftPressed = false;
    bool RightPressed = false;
    bool ConfirmPressed = false;
    bool CancelPressed = false;
    // A gamepad has no pointer to show what it would press, so while one is in use an open menu always has a focus.
    bool GamepadInUse = false;
    std::string ComposingText;
    // In the order they came.
    std::vector<UiEdit> Edits;
    std::string ClipboardText;
};

struct InputFocus {
    static constexpr std::string_view ResourceName = "InputFocus";

    world::EntityRef Focused{};
};

// What UiRequestedAction::Input says when a text field asks.
inline constexpr f32 TextInputTyped = 0.0f;
inline constexpr f32 TextInputSubmitted = 1.0f;
// The field lost the focus after its text was changed.
inline constexpr f32 TextInputLeft = 2.0f;
// Up on the first line of a MultiLine field and Down on its last.
inline constexpr f32 TextInputAbove = 3.0f;
inline constexpr f32 TextInputBelow = 4.0f;

struct UiRequestedAction {
    core::StringId Action;
    f32 Input = 0.0f;
    std::string Text;
    std::optional<u32> Item;
    core::StringId List;

    bool operator==(const UiRequestedAction&) const = default;
};

struct UiInputResult {
    static constexpr std::string_view ResourceName = "UiInputResult";

    bool PointerUsed = false;
    // The payload of the DragSource being dragged; nothing while none is.
    std::optional<std::string> Dragged;
    // A click here would go to the UI.
    bool PointerOverUi = false;
    bool WheelUsed = false;
    bool NavigationUsed = false;
    bool AllInputUsed = false;
    std::vector<UiRequestedAction> Actions;
    std::vector<core::SoundCuePath> Sounds;
    bool TextEditing = false;
    core::Vec2 TextAreaMinPixels{0.0f, 0.0f};
    core::Vec2 TextAreaSizePixels{0.0f, 0.0f};
    f32 TextCaretOffsetPixels = 0.0f;
    // The field took the IME's unfinished text as typed, so the IME must drop its copy.
    bool CompositionCommitted = false;
    std::optional<std::string> CopiedText;
};

enum class UiInputMode : u8 {
    Game,
    Menu,
};

struct UiScreenLayer {
    std::string Path;
    UiInputMode InputMode = UiInputMode::Game;
    core::StringId CancelAction;
    std::vector<world::EntityRef> Roots;
    world::EntityRef SavedFocus{};
};

struct UiScreens {
    static constexpr std::string_view ResourceName = "UiScreens";

    std::vector<UiScreenLayer> Layers;
};

struct UiDrawOutput {
    static constexpr std::string_view ResourceName = "UiDrawOutput";

    core::UiDrawList DrawList;
};

using UiStrings = std::unordered_map<core::StringId, std::string, core::StringIdHasher>;

struct UiStringTable {
    static constexpr std::string_view ResourceName = "UiStringTable";

    UiStrings Strings;
    UiStrings FallbackStrings;

    [[nodiscard]] static core::Result<UiStringTable> FromJson(const core::Json& Table);
};

struct UiLocale {
    static constexpr std::string_view ResourceName = "UiLocale";

    std::string Language;
    std::string DefaultLanguage;
    bool PseudoLocalized = false;
};

using UiFileReader = std::function<core::Result<std::vector<u8>>(std::string_view Path)>;

struct UiImageInfo {
    u32 BindlessTextureIndex = core::UiNoTexture;
    core::Vec2 SizePixels{0.0f, 0.0f};
};

// Triangles laid out in a box of SizePixels, which a DrawingNode stretches over itself.
struct UiDrawing {
    core::Vec2 SizePixels{1.0f, 1.0f};
    std::vector<core::UiVertex> Vertices;
    std::vector<u32> Indices;
};

struct UiNodeRect {
    core::Vec2 MinPixels{0.0f, 0.0f};
    core::Vec2 SizePixels{0.0f, 0.0f};
};

using UiImageResolver = std::function<std::optional<UiImageInfo>(std::string_view Path)>;

struct UiVideoPlayOptions {
    u64 NodeKey = 0;
    std::string_view Video;
    bool Loop = false;
    core::StringId FinishedAction;
};

struct UiVideoFrame {
    u32 LumaTextureIndex = core::UiNoTexture;
    core::UiVideoPlanes Chroma{};
};

using UiVideoPlayer = std::function<std::optional<UiVideoFrame>(const UiVideoPlayOptions& Show)>;

inline constexpr std::string_view EngineContentLanguage = "ko";

enum class UiLanguageSource : u8 {
    Chosen,
    Os,
    Default,
};

struct UiStartLanguageOptions {
    std::string_view Chosen;
    std::span<const std::string> OsLanguages;
    std::span<const std::string> SupportedLanguages;
    std::string_view DefaultLanguage;
};

struct UiStartLanguage {
    std::string Language;
    UiLanguageSource Source = UiLanguageSource::Default;
};

[[nodiscard]] UiStartLanguage PickStartLanguage(const UiStartLanguageOptions& Options);

enum class UiPurpose : u8 {
    Runtime,
    Editor,
};

inline constexpr std::string_view EditorStringTableFolder = "engine://editor/localization/";

// The files a language's texts are read from, there or not.
[[nodiscard]] std::vector<std::string> ListStringTables(UiPurpose Purpose, std::string_view Language);

struct UiWorldConfig {
    UiPurpose Purpose = UiPurpose::Runtime;
    UiFileReader ReadFile;
    UiImageResolver ResolveImage;
    UiVideoPlayer PlayVideo;
    u32 GlyphAtlasSizePixels = 2048;
    std::string DefaultLanguage;
};

struct UiGlyphAtlasInfo {
    u32 WidthPixels = 0;
    u32 HeightPixels = 0;
    std::span<const u8> Pixels;
    u64 Revision = 0;
};

struct UiFrameOptions {
    f64 DeltaSec = 0.0;
    u32 DisplayWidthPixels = 0;
    u32 DisplayHeightPixels = 0;
    UiSafeArea SafeArea{};
    UiWorldView WorldView{};
    // Images are resolved again when this changes, because a swapped image has a new texture.
    u64 ImageRevision = 0;
};

class UiWorld {
public:
    explicit UiWorld(UiWorldConfig Config = {});
    ~UiWorld();

    UiWorld(const UiWorld&) = delete;
    UiWorld& operator=(const UiWorld&) = delete;

    [[nodiscard]] UiPurpose GetPurpose() const noexcept;
    [[nodiscard]] world::World& GetWorld() noexcept;
    [[nodiscard]] const world::World& GetWorld() const noexcept;
    [[nodiscard]] UiScheduler& GetSystems() noexcept;

    UiInputResult HandleInput(const UiInput& Input);

    [[nodiscard]] bool Update(const UiFrameOptions& Options);

    [[nodiscard]] core::Result<void> OpenScreen(std::string_view Path, const core::Json& Screen);
    [[nodiscard]] core::Result<void> CloseScreen(std::string_view Path);
    [[nodiscard]] core::Result<void> LoadScreen(std::string_view Path, const core::Json& Screen);
    [[nodiscard]] core::Result<void> ReloadScreen(std::string_view Path, const core::Json& Screen);
    // Reads it as OpenScreen would, also compares its texts with the default language, and opens nothing.
    [[nodiscard]] core::Result<void> CheckScreen(std::string_view Path, const core::Json& Screen) const;
    [[nodiscard]] core::Result<void> CheckStringTable(std::string_view Path, const core::Json& Table) const;
    void ClearScreens();
    [[nodiscard]] std::vector<std::string> GetOpenScreens() const;
    [[nodiscard]] bool IsScreenOpen(std::string_view Path) const;

    // An error means the old styles stay. Otherwise the text says which single styles were wrong and so did not change;
    // it is empty when all are right.
    [[nodiscard]] core::Result<std::string> LoadStyles();
    [[nodiscard]] core::Result<void> CheckStyles() const;

    void SetActionNames(std::vector<core::StringId> Names);

    void SetGameWorld(const world::World* Game) noexcept;
    [[nodiscard]] core::Result<void> SetLanguage(std::string_view Language);
    // Reads the shown language's files again.
    [[nodiscard]] core::Result<void> ReloadLanguage();
    void SetPseudoLocalized(bool PseudoLocalized);
    // The text a node with this key and these arguments shows; the key itself when no string table has it.
    [[nodiscard]] std::string GetText(core::StringId Key, const UiTextArgs& Args) const;

    [[nodiscard]] const core::UiDrawList& GetDrawList() const noexcept;

    void SetTexture(core::StringId Name, UiImageInfo Texture);
    void SetDrawing(core::StringId Name, UiDrawing Drawing);
    [[nodiscard]] bool EditText(std::string_view EntityName, std::optional<std::string> Text);
    [[nodiscard]] std::optional<UiNodeRect> FindNodeRect(std::string_view EntityName) const;

    [[nodiscard]] UiGlyphAtlasInfo GetGlyphAtlas() const noexcept;
    void SetGlyphAtlasTexture(u32 BindlessTextureIndex) noexcept;

    [[nodiscard]] core::Json Inspect() const;

private:
    friend core::Result<void> RegisterUi(UiWorld& Ui);

    struct Impl;
    std::unique_ptr<Impl> Self;
};

core::Result<void> RegisterUi(UiWorld& Ui);

}  // namespace plana::ui
