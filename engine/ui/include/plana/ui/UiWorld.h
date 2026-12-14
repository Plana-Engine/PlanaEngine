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

// The stages of the UI world, run in this order once per rendered frame (Bevy UI's system sets).
enum class UiStage : u8 {
    // Pointer, gamepad and keyboard focus.
    Focus = 0,
    // UI state made from the game (bindings, lists): may spawn and despawn UI entities.
    Prepare = 1,
    // Flexbox layout into NodeRuntimeComponent.
    Layout = 2,
    // What needs final boxes: clipping, transforms.
    PostLayout = 3,
    // Draw order and the frame's draw list (UiDrawOutput).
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
// Instantiated once, in engine/ui/src/UiWorld.cpp.
extern template class BasicSystemScheduler<ui::UiStage>;
}  // namespace plana::world

namespace plana::ui {

using UiScheduler = world::BasicSystemScheduler<UiStage>;
using UiSystemDescription = world::BasicSystemDescription<UiStage>;

// The UI clock (Bevy `Time<Real>` for UI): advances every rendered frame by real time, also while the game is paused
// or rewound.
struct UiTime {
    static constexpr std::string_view ResourceName = "UiTime";

    f64 DeltaSec = 0.0;
    f64 ElapsedSec = 0.0;
    u64 Frame = 0;
};

// The display the UI is drawn on: the window, or the DevTools game viewport.
struct UiViewport {
    static constexpr std::string_view ResourceName = "UiViewport";

    u32 WidthPixels = 0;
    u32 HeightPixels = 0;
};

// The game camera the UI places UiWorldAnchor nodes by, given each frame (UiFrameOptions::WorldView): where it is and
// its camera-relative view-projection (camera at the origin; clip space with y up, depth 0..1). Without one
// (Present false: no camera, a headless server) anchored nodes are hidden.
struct UiWorldView {
    static constexpr std::string_view ResourceName = "UiWorldView";

    bool Present = false;
    core::WorldPosition64 CameraPosition{};
    core::Mat4 CameraRelativeViewProjection{1.0f};
};

// How reference pixels become display pixels (Bevy `UiScale`, plus the reference resolution). Every length in a
// .ui.json file is a reference pixel; Factor = min(display width / reference width, display height / reference height)
// x UserScale, so the whole UI fits any aspect ratio and the spare axis grows through percentages and flex.
struct UiScale {
    static constexpr std::string_view ResourceName = "UiScale";

    f32 ReferenceWidthPixels = 1920.0f;
    f32 ReferenceHeightPixels = 1080.0f;
    // The player's UI size setting.
    f32 UserScale = 1.0f;
    // Computed each frame by UiWorld::Update.
    f32 Factor = 1.0f;
};

// Display pixels at each edge no UI root may cover: the window's safe area (notches, rounded corners) plus a TV
// overscan margin. Roots are laid out inside the rest of the display.
struct UiSafeArea {
    static constexpr std::string_view ResourceName = "UiSafeArea";

    f32 LeftPixels = 0.0f;
    f32 TopPixels = 0.0f;
    f32 RightPixels = 0.0f;
    f32 BottomPixels = 0.0f;
};

// The player's input the UI reads this frame (UiWorld::HandleInput): the pointer in display pixels and the UI
// navigation actions (the "Ui" input context's ui_up, ui_down, ui_left, ui_right, ui_confirm, ui_cancel). Presses are
// the ones of this frame only.
struct UiInput {
    static constexpr std::string_view ResourceName = "UiInput";

    // False while there is no pointer on the UI: the mouse is locked to turn a camera, or no mouse.
    bool PointerPresent = false;
    core::Vec2 PointerPixels{0.0f, 0.0f};
    bool PointerPressed = false;
    bool PointerDown = false;
    bool PointerReleased = false;
    bool UpPressed = false;
    bool DownPressed = false;
    bool LeftPressed = false;
    bool RightPressed = false;
    bool ConfirmPressed = false;
    bool CancelPressed = false;
};

// The Button that keyboard and gamepad navigation and confirm act on (Bevy `InputFocus`); unset when none has it.
// Navigation gives it to the nearest Button in the pressed direction, the first press to the top-left Button, a click
// to the clicked Button. An entity reference, so a screen reloaded in place keeps it.
struct InputFocus {
    static constexpr std::string_view ResourceName = "InputFocus";

    world::EntityRef Focused{};
};

// A UiAction the input asked for, with the value of the widget that asked (gameplay::UiActionRequest).
struct UiRequestedAction {
    core::StringId Action;
    // A Slider's new value, a Checkbox's 1 (checked) or 0; 0 from a plain Button.
    f32 Input = 0.0f;

    bool operator==(const UiRequestedAction&) const = default;
};

// What the UI did with this frame's input (UiWorld::HandleInput), so the game does not also act on it.
struct UiInputUse {
    static constexpr std::string_view ResourceName = "UiInputUse";

    // The pointer press or release was on a Button (or ended a press that began on one).
    bool PointerUsed = false;
    // A navigation or confirm press moved or used the focus.
    bool NavigationUsed = false;
    // A menu screen is open (UiInputMode::Menu): the game gets none of this frame's input and the mouse stays free.
    bool AllInputUsed = false;
    // The UiActions of the Buttons pressed and the Sliders and Checkboxes changed (and the cancel_action of a
    // cancelled menu), in input order.
    std::vector<UiRequestedAction> Actions;
    // The click_sound cues of those Buttons' styles, to play in 2D, in press order.
    std::vector<core::SoundCuePath> Sounds;
};

// Who gets the input while a screen is open, from its file's "input_mode".
enum class UiInputMode : u8 {
    // "game" (the default; a HUD): the game keeps its input; the pointer clicks the screen's Buttons.
    Game,
    // "menu": the UI takes all input; keyboard and gamepad move the focus between this screen's Buttons, and Buttons
    // of screens under it take no input.
    Menu,
};

// One open screen.
struct UiScreenLayer {
    // Its file, such as "game://ui/pause_menu.ui.json".
    std::string Path;
    UiInputMode InputMode = UiInputMode::Game;
    // The UiAction a cancel press (ui_cancel: Esc, gamepad East) sends while this menu is the top one; unset: none.
    core::StringId CancelAction;
    // Its entities without a parent.
    std::vector<world::EntityRef> Roots;
    // Where the focus was when a screen opened over it; it returns there when that screen closes.
    world::EntityRef SavedFocus{};
};

// The open screens, bottom first (UiWorld::OpenScreen): a later screen draws over the earlier ones.
struct UiScreens {
    static constexpr std::string_view ResourceName = "UiScreens";

    std::vector<UiScreenLayer> Layers;
};

// The frame's draw list, made by ui.stack in display pixels.
struct UiDrawOutput {
    static constexpr std::string_view ResourceName = "UiDrawOutput";

    core::UiDrawList DrawList;
};

// The strings Text keys name: key to string, "{name}" marking where a Text's argument goes. Set by
// UiWorld::SetLanguage from the language's string table files.
// Strings by key.
using UiStrings = std::unordered_map<core::StringId, std::string, core::StringIdHasher>;

struct UiStringTable {
    static constexpr std::string_view ResourceName = "UiStringTable";

    // The shown language's strings.
    UiStrings Strings;
    // The default language's, for a key the shown language lacks; empty when the default language is shown.
    UiStrings FallbackStrings;

    // Reads a string table file: one JSON object of keys and strings ({"hud.ammo": "탄약 {ammo}"}).
    [[nodiscard]] static core::Result<UiStringTable> FromJson(const core::Json& Table);
};

// The language the UI shows (UiWorld::SetLanguage), the one every key needs a string in, and whether strings are
// pseudo-localized: 40% longer and between [ ], to find text that would not fit a longer language.
struct UiLocale {
    static constexpr std::string_view ResourceName = "UiLocale";

    std::string Language;
    std::string DefaultLanguage;
    bool PseudoLocalized = false;
};

// Reads a content file (engine:// or game://) for the UI: its fonts and string tables. A file that does not exist is
// ErrorCode::NotFound.
using UiFileReader = std::function<core::Result<std::vector<u8>>(std::string_view Path)>;

// An image the renderer holds for the UI: its bindless texture and its size in image pixels.
struct UiImageInfo {
    u32 BindlessTextureIndex = core::UiNoTexture;
    core::Vec2 SizePixels{0.0f, 0.0f};
};

// Finds the UI image at a cooked texture key: nullopt while it is not ready or when it cannot load (the resolver logs
// why). Asked again each frame until it answers.
using UiImageResolver = std::function<std::optional<UiImageInfo>(std::string_view Path)>;

// The language engine:// string tables are written in. plana.exe, which has no game project, shows it.
inline constexpr std::string_view EngineContentLanguage = "ko";

// Where the language the UI starts in came from (PickStartLanguage).
enum class UiLanguageSource : u8 {
    // The player's saved setting, or the --language a run was given.
    Chosen,
    // The OS's preferred UI languages.
    Os,
    // The project's default language: nothing above named a language the project supports.
    Default,
};

struct UiStartLanguageOptions {
    std::string_view Chosen;
    // Most wanted first, such as "ko-kr" (platform::Platform::GetPreferredLanguages).
    std::span<const std::string> OsLanguages;
    std::span<const std::string> SupportedLanguages;
    std::string_view DefaultLanguage;
};

struct UiStartLanguage {
    std::string Language;
    UiLanguageSource Source = UiLanguageSource::Default;
};

// The language the UI starts in: Chosen if the project supports it, else the first OS language it supports (an OS
// language matches its own code or its language part: "ko-kr" -> "ko"), else the default language.
[[nodiscard]] UiStartLanguage PickStartLanguage(const UiStartLanguageOptions& Options);

// Given when a UiWorld is made.
struct UiWorldConfig {
    // Without one, no font loads and no text draws.
    UiFileReader ReadFile;
    // Without one, no image draws (ImageNode, panel style images).
    UiImageResolver ResolveImage;
    // Width and height of the glyph atlas: one-channel signed distance fields of every glyph drawn since it was last
    // emptied. A full atlas is emptied and every text placed again.
    u32 GlyphAtlasSizePixels = 2048;
    // The project's default language (a language code such as "ko"): every key needs a string in its tables, and
    // other languages fall back to it. Empty: no string table loads and every text shows its key.
    std::string DefaultLanguage;
};

// The glyph atlas image for the renderer: Width x Height bytes, rows top to bottom.
struct UiGlyphAtlasInfo {
    u32 WidthPixels = 0;
    u32 HeightPixels = 0;
    std::span<const u8> Pixels;
    // Changes whenever a pixel does.
    u64 Revision = 0;
};

// Input of UiWorld::Update: one rendered frame.
struct UiFrameOptions {
    f64 DeltaSec = 0.0;
    u32 DisplayWidthPixels = 0;
    u32 DisplayHeightPixels = 0;
    UiSafeArea SafeArea{};
    UiWorldView WorldView{};
};

// The UI's own world: UI entities live here, apart from the game World, so rewinds, saves and network sync never see
// them. It is a world::World run by its own scheduler with the UiStage stages and the UI clock; a different type from
// the game World, so the two cannot be mixed up. Owned by the runtime (one per Runtime), empty until RegisterUi.
class UiWorld {
public:
    explicit UiWorld(UiWorldConfig Config = {});
    ~UiWorld();

    UiWorld(const UiWorld&) = delete;
    UiWorld& operator=(const UiWorld&) = delete;

    [[nodiscard]] world::World& GetWorld() noexcept;
    [[nodiscard]] const world::World& GetWorld() const noexcept;
    [[nodiscard]] UiScheduler& GetSystems() noexcept;

    // Runs the Focus stage on this frame's input, before the game's ticks see it (the UI takes input first): Button
    // interactions, the input focus and the pressed Buttons' actions, on the layout of the last Update. The caller
    // keeps what the result says the UI used from the game and sends its actions to the game.
    [[nodiscard]] UiInputUse HandleInput(const UiInput& Input);

    // Advances the UI clock, sets the display, safe area and scale, then runs the stages after Focus. False when the
    // schedule cannot be built (nothing runs).
    [[nodiscard]] bool Update(const UiFrameOptions& Options);

    // Screen files (.ui.json) are the scene format with a "screen" name in place of "scene_name", holding only UI
    // components, every entity with a uuid; "input_mode" ("game" or "menu") and a menu's "cancel_action" are
    // optional. Path names the file in messages. On an error nothing changes.
    //
    // Opens a screen over the open ones. A screen already open stays as it is, in its place in the stack, so a game may
    // open its HUD on every scene load without remembering whether it did.
    [[nodiscard]] core::Result<void> OpenScreen(std::string_view Path, const core::Json& Screen);
    // Closes an open screen; the focus returns to where it was on the screen now on top.
    [[nodiscard]] core::Result<void> CloseScreen(std::string_view Path);
    // Shows only this screen, closing the others. When it is open it reloads in place: entities keep their identity by
    // uuid, so what the UI keeps on them (focus, scroll) stays.
    [[nodiscard]] core::Result<void> LoadScreen(std::string_view Path, const core::Json& Screen);
    // Reloads an open screen in place (hot reload), keeping the others.
    [[nodiscard]] core::Result<void> ReloadScreen(std::string_view Path, const core::Json& Screen);
    // The open screens' paths, bottom first.
    [[nodiscard]] std::vector<std::string> GetOpenScreens() const;
    [[nodiscard]] bool IsScreenOpen(std::string_view Path) const;

    // Reads the style files (UiStyleFiles) into UiStyles, after RegisterUi and on hot reload. Refused, keeping the
    // styles it had, when a file is broken or the loaded screen names a style the files no longer have.
    [[nodiscard]] core::Result<void> LoadStyles();

    // The UI actions the game handles (gameplay::UiActionNames): a screen naming another in a UiAction does not load.
    void SetActionNames(std::vector<core::StringId> Names);

    // The game World that UiBind and UiList read, never write; the runtime gives its own. Set it before loading a
    // screen with bindings: loading checks every source against the game's resources.
    void SetGameWorld(const world::World* Game) noexcept;
    // Shows Language (a code such as "ko" or "en-us"): loads engine://loc/<Language>.json and
    // game://loc/<Language>.json (the game's string wins for a key both have), and the default language's as the
    // fallback. Every text resolves and is shaped again on the next Update. The default language needs at least one of
    // its two files; another language's keys missing there fall back with a warning. On an error the shown language
    // stays.
    [[nodiscard]] core::Result<void> SetLanguage(std::string_view Language);
    void SetPseudoLocalized(bool PseudoLocalized);

    // The draw list of the last Update (empty before the first, or without RegisterUi).
    [[nodiscard]] const core::UiDrawList& GetDrawList() const noexcept;

    // The glyph atlas to upload when its Revision changed, and the bindless texture the renderer keeps it in.
    [[nodiscard]] UiGlyphAtlasInfo GetGlyphAtlas() const noexcept;
    void SetGlyphAtlasTexture(u32 BindlessTextureIndex) noexcept;

    // Entity count, resources and the schedule.
    [[nodiscard]] core::Json Inspect() const;

private:
    friend core::Result<void> RegisterUi(UiWorld& Ui);

    struct Impl;
    std::unique_ptr<Impl> Self;
};

// Adds the UI: components, resources, the layout and text services and the ui.* systems (Bevy `UiPlugin`). Only
// plana::runtime calls it; a build or run without UI (headless servers) never does.
core::Result<void> RegisterUi(UiWorld& Ui);

}  // namespace plana::ui
