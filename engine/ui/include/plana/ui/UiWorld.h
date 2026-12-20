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
using UiSystemDescription = world::BasicSystemDescription<UiStage>;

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

    bool Present = false;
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
    Submit,
    Cancel,
};

// One edit key a person pressed (repeats included) while a TextInput is being edited; Extend moves the caret and keeps
// the selection's other end (Shift).
struct UiEditPress {
    UiEditKey Key = UiEditKey::Left;
    bool Extend = false;

    bool operator==(const UiEditPress&) const = default;
};

struct UiInput {
    static constexpr std::string_view ResourceName = "UiInput";

    bool PointerPresent = false;
    core::Vec2 PointerPixels{0.0f, 0.0f};
    bool PointerPressed = false;
    bool PointerDown = false;
    bool PointerReleased = false;
    // Mouse wheel notches this frame; positive scrolls up.
    f32 WheelSteps = 0.0f;
    bool UpPressed = false;
    bool DownPressed = false;
    bool LeftPressed = false;
    bool RightPressed = false;
    bool ConfirmPressed = false;
    bool CancelPressed = false;
    // Text the person finished typing this frame (UTF-8), the IME's unfinished text now, and the edit keys in order.
    std::string TypedText;
    std::string ComposingText;
    std::vector<UiEditPress> EditPresses;
    // The clipboard's text, read only for a frame that holds a Paste press.
    std::string ClipboardText;
};

struct InputFocus {
    static constexpr std::string_view ResourceName = "InputFocus";

    world::EntityRef Focused{};
};

struct UiRequestedAction {
    core::StringId Action;
    f32 Input = 0.0f;
    std::string Text;
    // The UiList row the control is in, if any: its item index, and the name of the list's entity.
    std::optional<u32> Item;
    core::StringId List;

    bool operator==(const UiRequestedAction&) const = default;
};

struct UiInputUse {
    static constexpr std::string_view ResourceName = "UiInputUse";

    bool PointerUsed = false;
    bool WheelUsed = false;
    bool NavigationUsed = false;
    bool AllInputUsed = false;
    std::vector<UiRequestedAction> Actions;
    std::vector<core::SoundCuePath> Sounds;
    // A TextInput is being edited: the platform takes typed text and its IME draws near TextAreaMinPixels.
    bool TextEditing = false;
    core::Vec2 TextAreaMinPixels{0.0f, 0.0f};
    core::Vec2 TextAreaSizePixels{0.0f, 0.0f};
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

struct UiNodeRect {
    core::Vec2 MinPixels{0.0f, 0.0f};
    core::Vec2 SizePixels{0.0f, 0.0f};
};

using UiImageResolver = std::function<std::optional<UiImageInfo>(std::string_view Path)>;

// One drawn VideoNode this frame. NodeKey names the Node (a new Node, even at the same place, is a new key).
struct UiVideoShow {
    u64 NodeKey = 0;
    std::string_view Video;
    bool Loop = false;
    core::StringId FinishedAction;
};

// The picture to draw: its Y plane and its half-size U (blue) and V (red) planes.
struct UiVideoFrame {
    u32 LumaTextureIndex = core::UiNoTexture;
    core::UiVideoPlanes Chroma{};
};

// Plays the video and returns its current picture, or nothing yet. The runtime stops a video its Node did not show in a
// frame.
using UiVideoPlayer = std::function<std::optional<UiVideoFrame>(const UiVideoShow& Show)>;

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

    [[nodiscard]] UiInputUse HandleInput(const UiInput& Input);

    [[nodiscard]] bool Update(const UiFrameOptions& Options);

    [[nodiscard]] core::Result<void> OpenScreen(std::string_view Path, const core::Json& Screen);
    [[nodiscard]] core::Result<void> CloseScreen(std::string_view Path);
    [[nodiscard]] core::Result<void> LoadScreen(std::string_view Path, const core::Json& Screen);
    [[nodiscard]] core::Result<void> ReloadScreen(std::string_view Path, const core::Json& Screen);
    void ClearScreens();
    [[nodiscard]] std::vector<std::string> GetOpenScreens() const;
    [[nodiscard]] bool IsScreenOpen(std::string_view Path) const;

    [[nodiscard]] core::Result<void> LoadStyles();

    void SetActionNames(std::vector<core::StringId> Names);

    void SetGameWorld(const world::World* Game) noexcept;
    [[nodiscard]] core::Result<void> SetLanguage(std::string_view Language);
    void SetPseudoLocalized(bool PseudoLocalized);

    [[nodiscard]] const core::UiDrawList& GetDrawList() const noexcept;

    // The texture TextureNodes named Name draw (a 3D view rendered to a texture); set again whenever it changes.
    void SetTexture(core::StringId Name, UiImageInfo Texture);
    // Focuses the TextInput named EntityName, sets its text and starts editing it with the caret at the end, as if the
    // person had clicked it (a chat field that stays ready for the next message). False when no such field exists.
    [[nodiscard]] bool EditText(std::string_view EntityName, std::string Text);
    // Where the named Node was placed by the last Update, while it is shown.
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
