//! The window with its keyboard, mouse, gamepads, clipboard and dialogs; or, without a window, input from code alone.

mod gamepads;
mod keys;
mod sdl_calls;
mod window;

use std::collections::{BTreeMap, VecDeque};
use std::sync::{Arc, Mutex, PoisonError};

use plana_core::NamedEnum;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use sdl3::messagebox::{MessageBoxFlag, show_simple_message_box};

pub use self::keys::read_key_label;
pub use self::window::DrawableWindow;
use self::window::Window;
use crate::held::Held;
use plana_core::input::GamepadFamily;
use plana_core::input::{
    InputFrame, KeyCode, KeySet, MAX_LOCAL_PLAYERS, PointerShape, TextEdit, TextInputFrame,
};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum PlatformMode {
    #[default]
    Headless,
    Window,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct WindowSafeArea {
    pub left_pixels: u32,
    pub top_pixels: u32,
    pub right_pixels: u32,
    pub bottom_pixels: u32,
}

#[derive(Clone, Debug)]
pub struct WindowDescription {
    pub title: String,
    pub width: u32,
    pub height: u32,
    pub resizable: bool,
    pub maximized: bool,
    pub hidden: bool,
    pub headless_safe_area: WindowSafeArea,
}

impl Default for WindowDescription {
    fn default() -> Self {
        Self {
            title: "PlanaEngine".to_owned(),
            width: 1280,
            height: 720,
            resizable: true,
            maximized: false,
            hidden: false,
            headless_safe_area: WindowSafeArea::default(),
        }
    }
}

/// Where a window lies on the desktop while it is not maximized, in the desktop's coordinates.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct WindowPlacement {
    pub x: i32,
    pub y: i32,
    pub width: i32,
    pub height: i32,
    pub maximized: bool,
}

/// Where text is typed in the window; the input method shows its own window there.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct TextInputArea {
    pub min_pixels: Vec2,
    pub size_pixels: Vec2,
    pub caret_offset_pixels: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct TextInputState {
    /// `None` while no text is typed.
    pub area: Option<TextInputArea>,
    pub drop_composition: bool,
}

/// Tells the person why the program ends, in a box of its own.
pub fn show_error(message: &str) {
    if let Err(problem) =
        show_simple_message_box(MessageBoxFlag::ERROR, "PlanaEngine", message, None)
    {
        log::error!("The error was not shown: {problem}");
    }
}

#[derive(Clone, Debug, Default)]
pub struct PlatformConfig {
    pub mode: PlatformMode,
    pub window: WindowDescription,
}

/// What each local player's gamepad held down in the frame before, whichever gamepad that was.
#[derive(Default)]
struct PlayerKeys([KeySet; MAX_LOCAL_PLAYERS]);

impl PlayerKeys {
    fn add_changes_to(&mut self, frame: &mut InputFrame) {
        for (gamepad, down) in frame.player_gamepads.iter_mut().zip(&mut self.0) {
            gamepad
                .keys
                .add_changes_since(std::mem::replace(down, gamepad.keys.down));
        }
    }
}

/// Frames of input that code made, waiting for the frame that takes them.
#[derive(Default)]
struct InjectedInput {
    frames: VecDeque<InputFrame>,
    player_keys: PlayerKeys,
}

impl InjectedInput {
    /// `keys_down` is what was down before, and then what the frame holds down.
    fn take(&mut self, tick: u64, delta_sec: f32, keys_down: &mut KeySet) -> Option<InputFrame> {
        let mut frame = self.frames.pop_front()?;
        frame.tick = tick;
        frame.delta_sec = delta_sec;
        frame.injected = true;
        frame
            .keys
            .add_changes_since(std::mem::replace(keys_down, frame.keys.down));
        self.player_keys.add_changes_to(&mut frame);
        Some(frame)
    }
}

/// Who shows the dialog for files, and so gets what is picked in it.
#[derive(Clone, Copy, Debug, PartialEq, Eq, PartialOrd, Ord)]
pub enum FileAsker {
    Import,
    AiChat,
}

/// A picture that another program copied.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum ClipboardImage {
    /// The bytes of a PNG file.
    Png(Vec<u8>),
    Pixels {
        width: u32,
        height: u32,
        rgba8: Vec<u8>,
    },
}

/// What a file dialog gave; it answers from a thread of its own.
#[derive(Default)]
struct DialogAnswer {
    picked: BTreeMap<FileAsker, Vec<String>>,
    picked_folder: Option<String>,
    error: Option<String>,
}

/// What is the same with and without a window.
#[derive(Default)]
struct State {
    quit_requested: bool,
    confirm_on_close: bool,
    close_requested: bool,
    screenshot_key_pressed: bool,
    full_screen_key_off: bool,
    width: u32,
    height: u32,
    keyboard_mouse_down: KeySet,
    gamepad_down: KeySet,
    previous_down: KeySet,
    pointer_position: Option<Vec2>,
    asked_pointer_shape: PointerShape,
    pointer_shape: PointerShape,
    /// 0 counts as 1.
    local_player_count: usize,
    text: TextInputFrame,
    text_input_on: bool,
    opened_files: Vec<String>,
    dialog: Arc<Mutex<DialogAnswer>>,
}

impl State {
    fn request_close(&mut self) {
        if self.confirm_on_close {
            self.close_requested = true;
        } else {
            self.quit_requested = true;
        }
    }

    fn finish_frame(&mut self, frame: &mut InputFrame) {
        frame.keys.down = self.keyboard_mouse_down;
        frame.keys.down.add_all(self.gamepad_down);
        frame.keys.add_changes_since(self.previous_down);
        self.previous_down = frame.keys.down;
        frame.pointer_position = self.pointer_position;
        frame.quit_requested = self.quit_requested;
    }
}

pub struct Platform {
    config: PlatformConfig,
    state: State,
    window: Option<Held<Window>>,
    last_polled_tick: u64,
    devices: InjectedInput,
    game: InjectedInput,
    /// What the last injected game frame held down, until the devices play again.
    game_keys_down: Option<KeySet>,
    /// Copy and paste inside the process, where there is no system clipboard.
    headless_clipboard: String,
    headless_clipboard_image: Option<ClipboardImage>,
}

impl Platform {
    pub fn new(config: PlatformConfig) -> Result<Self> {
        let mut state = State {
            width: config.window.width,
            height: config.window.height,
            ..State::default()
        };
        let window = match config.mode {
            PlatformMode::Headless => {
                log::info!(
                    "Initialized Headless platform ({}x{} virtual)",
                    state.width,
                    state.height
                );
                None
            }
            PlatformMode::Window => {
                let window = Window::open(&config.window, &mut state)?;
                log::info!(
                    "Initialized SDL3 Window '{}' ({}x{})",
                    config.window.title,
                    state.width,
                    state.height
                );
                Some(Held::new(window))
            }
        };
        Ok(Self {
            config,
            state,
            window,
            last_polled_tick: 0,
            devices: InjectedInput::default(),
            game: InjectedInput::default(),
            game_keys_down: None,
            headless_clipboard: String::new(),
            headless_clipboard_image: None,
        })
    }

    pub fn poll_events(&mut self, tick: u64, delta_sec: f32) -> InputFrame {
        self.last_polled_tick = tick;
        self.show_asked_pointer_shape();
        if let Some(mut frame) = self
            .devices
            .take(tick, delta_sec, &mut self.state.previous_down)
        {
            if frame.quit_requested {
                self.state.request_close();
                frame.quit_requested = self.state.quit_requested;
            }
            return frame;
        }
        let mut frame = InputFrame {
            tick,
            delta_sec,
            ..InputFrame::default()
        };
        if let Some(window) = &mut self.window {
            window.poll(&mut self.state, &mut frame);
        }
        self.state.finish_frame(&mut frame);
        frame
    }

    /// Comes in as if the devices had made it.
    pub fn inject_input(&mut self, frame: InputFrame) {
        self.devices.frames.push_back(frame);
    }
    /// Plays the game in place of the devices for one frame; an Editor around the game does not see it.
    pub fn inject_game_input(&mut self, frame: InputFrame) {
        self.game.frames.push_back(frame);
    }
    /// A new play inherits neither queued input nor held keys from the previous one.
    pub fn reset_game_input(&mut self) {
        self.game = InjectedInput::default();
        self.game_keys_down = None;
    }
    /// The next injected game frame, or else what the devices gave.
    pub fn take_game_input(&mut self, devices: &InputFrame) -> InputFrame {
        let mut down = self
            .game_keys_down
            .unwrap_or(devices.keys.down.without(devices.keys.pressed));
        if let Some(mut injected) = self.game.take(devices.tick, devices.delta_sec, &mut down) {
            injected.for_game = true;
            injected.quit_requested = devices.quit_requested;
            self.game_keys_down = Some(down);
            return injected;
        }
        let mut own = devices.clone();
        if let Some(before) = self.game_keys_down.take() {
            own.keys.add_changes_since(before);
        }
        own
    }

    /// With more than one, `InputFrame::player_gamepads` holds each player's own gamepad.
    pub fn set_local_player_count(&mut self, count: usize) {
        self.state.local_player_count = count;
        if let Some(window) = &mut self.window {
            window.gamepads.seats.set_players(count);
        }
    }

    pub fn request_quit(&mut self) {
        self.state.quit_requested = true;
    }
    pub fn should_quit(&self) -> bool {
        self.state.quit_requested
    }
    /// While on, closing the window does not quit: `take_close_request` tells the Editor, which asks and then calls
    /// `request_quit`.
    pub fn set_confirm_on_close(&mut self, asks: bool) {
        self.state.confirm_on_close = asks;
    }
    pub fn take_close_request(&mut self) -> bool {
        std::mem::take(&mut self.state.close_requested)
    }

    /// In pixels; 0 while the window is minimized.
    pub fn window_width(&self) -> u32 {
        self.state.width
    }
    pub fn window_height(&self) -> u32 {
        self.state.height
    }
    pub fn window_safe_area(&self) -> WindowSafeArea {
        match &self.window {
            Some(window) => window.safe_area(&self.state),
            None => self.config.window.headless_safe_area,
        }
    }
    /// For the renderer to draw into. `None` also for a window that no screen shows.
    pub fn drawable_window(&self) -> Option<DrawableWindow> {
        self.window.as_deref().and_then(Window::drawable)
    }
    /// In lower case, such as "ko-kr", the most wanted first; none without a window.
    pub fn preferred_languages(&self) -> Vec<String> {
        let is_shown = self.window.is_some();
        sys_locale::get_locales()
            .filter(|_| is_shown)
            .map(|name| name.to_ascii_lowercase())
            .collect()
    }

    /// Whether the mouse is locked now.
    pub fn lock_mouse(&mut self) -> bool {
        self.window.as_deref_mut().is_some_and(Window::lock_mouse)
    }
    pub fn unlock_mouse(&mut self) {
        if let Some(window) = &mut self.window {
            window.unlock_mouse();
        }
    }
    pub fn is_mouse_locked(&self) -> bool {
        self.window
            .as_deref()
            .is_some_and(|window| window.mouse_locked)
    }

    /// Shows or hides the pointer over the window.
    pub fn show_pointer(&mut self, shown: bool) {
        if let Some(window) = &self.window {
            window.show_pointer(shown);
        }
    }

    /// Shown from the next poll to the one after it, so whoever wants the shape asks in every frame.
    pub fn ask_pointer_shape(&mut self, shape: PointerShape) {
        if shape != PointerShape::Arrow {
            self.state.asked_pointer_shape = shape;
        }
    }
    pub fn pointer_shape(&self) -> PointerShape {
        self.state.pointer_shape
    }
    fn show_asked_pointer_shape(&mut self) {
        let asked = std::mem::take(&mut self.state.asked_pointer_shape);
        if asked != self.state.pointer_shape {
            self.state.pointer_shape = asked;
            if let Some(window) = &mut self.window {
                window.set_pointer_shape(asked);
            }
        }
    }

    /// Always without a window.
    pub fn has_window_focus(&self) -> bool {
        self.window.as_deref().is_none_or(Window::has_focus)
    }
    /// In front of the other windows, also from the task bar.
    pub fn raise_window(&mut self) {
        if let Some(window) = &mut self.window {
            window.raise();
        }
    }
    /// Asks for attention in the taskbar until the window gets the focus.
    pub fn flash_window(&mut self) {
        if let Some(window) = &mut self.window {
            window.flash();
        }
    }
    pub fn set_window_title(&mut self, title: &str) {
        if let Some(window) = &mut self.window {
            window.set_title(title);
        }
    }
    /// `None` without a window, or while it is minimized or full screen.
    pub fn window_placement(&mut self) -> Option<WindowPlacement> {
        self.window.as_deref_mut()?.placement()
    }
    /// A window that would lie outside every display opens on the main one, and one too large for its display shrinks.
    pub fn set_window_placement(&mut self, placement: WindowPlacement) {
        if let Some(window) = &mut self.window {
            window.set_placement(placement);
        }
    }
    pub fn set_smallest_window_size(&mut self, width: u32, height: u32) {
        if let Some(window) = &mut self.window {
            window.set_smallest_size(width, height);
        }
    }
    /// How much larger the desktop shows text and buttons than at 100 %.
    pub fn display_scale(&self) -> f32 {
        self.window.as_deref().map_or(1.0, Window::display_scale)
    }
    pub fn set_window_full_screen(&mut self, full_screen: bool) {
        if let Some(window) = &mut self.window {
            window.set_full_screen(full_screen);
        }
    }
    pub fn is_window_full_screen(&self) -> bool {
        self.window.as_deref().is_some_and(Window::is_full_screen)
    }
    /// Alt+Enter; on at the start.
    pub fn set_full_screen_key_enabled(&mut self, enabled: bool) {
        self.state.full_screen_key_off = !enabled;
    }

    /// Family of the gamepad used last (Xbox when none is connected or it cannot be told).
    pub fn gamepad_family(&self) -> GamepadFamily {
        self.window
            .as_deref()
            .map_or(GamepadFamily::Xbox, |window| window.gamepads.family())
    }

    pub fn consume_screenshot_key_press(&mut self) -> bool {
        std::mem::take(&mut self.state.screenshot_key_pressed)
    }

    /// `png` is offered beside the plain picture; empty for none.
    pub fn copy_image_to_clipboard(
        &self,
        width: u32,
        height: u32,
        rgba8: &[u8],
        png: &[u8],
    ) -> Result<()> {
        let Some(window) = &self.window else {
            return Err(Error::refused(
                "the clipboard is reached only in window mode",
            ));
        };
        let bmp = encode_bmp_rgb24(width, height, rgba8).ok_or_else(|| {
            Error::invalid(format!(
                "{} RGBA bytes are not a {width}x{height} image",
                rgba8.len()
            ))
        })?;
        window.copy_image(bmp, png.to_vec())
    }
    pub fn clipboard_image(&self) -> Option<ClipboardImage> {
        self.window.as_deref().map_or_else(
            || self.headless_clipboard_image.clone(),
            Window::clipboard_image,
        )
    }
    /// As if another program had copied it, where there is no system clipboard.
    pub fn inject_clipboard_image(&mut self, image: ClipboardImage) {
        self.headless_clipboard_image = Some(image);
    }
    /// The paths of files that another program copied, such as the Explorer.
    pub fn clipboard_files(&self) -> Vec<String> {
        self.window
            .as_ref()
            .map_or_else(Vec::new, |_| window::clipboard_files())
    }
    pub fn clipboard_text(&self) -> String {
        self.window
            .as_deref()
            .map_or_else(|| self.headless_clipboard.clone(), Window::clipboard_text)
    }
    pub fn set_clipboard_text(&mut self, text: &str) {
        match &self.window {
            Some(window) => window.set_clipboard_text(text),
            None => text.clone_into(&mut self.headless_clipboard),
        }
    }

    pub fn take_text_input(&mut self) -> TextInputFrame {
        // Enter, Tab and Escape may end the typing or go on in another field: what follows waits for the next frame.
        let leaves = |edit: &TextEdit| {
            matches!(
                edit,
                TextEdit::Key {
                    key: KeyCode::Enter | KeyCode::Tab | KeyCode::Escape,
                    ..
                }
            )
        };
        let text = &mut self.state.text;
        let end = text
            .edits
            .iter()
            .position(leaves)
            .map_or(text.edits.len(), |leaving| leaving + 1);
        let rest = text.edits.split_off(end);
        let edits = std::mem::replace(&mut text.edits, rest);
        let composition = if text.edits.is_empty() {
            text.composition.clone()
        } else {
            String::new()
        };
        TextInputFrame { composition, edits }
    }
    pub fn set_text_input(&mut self, text_input: &TextInputState) {
        if let Some(window) = &self.window {
            window.set_text_input(text_input, self.state.text_input_on);
        }
        if text_input.area.is_none() || text_input.drop_composition {
            self.state.text = TextInputFrame::default();
        }
        self.state.text_input_on = text_input.area.is_some();
    }
    pub fn inject_text_input(&mut self, typed: &str) {
        if self.state.text_input_on {
            self.state.text.type_text(typed);
        }
    }
    pub fn inject_text_edit_key(&mut self, key: KeyCode, shift: bool) {
        if self.state.text_input_on {
            self.state.text.edits.push(TextEdit::Key {
                key,
                shift,
                control: false,
                alt: false,
            });
        }
    }

    /// Dropped on the window or given at the start.
    pub fn take_opened_files(&mut self) -> Vec<String> {
        std::mem::take(&mut self.state.opened_files)
    }
    pub fn inject_opened_file(&mut self, path: &str) {
        self.state.opened_files.push(path.to_owned());
    }
    /// False without a window; a dialog that does not open shows later in `take_open_file_dialog_error`.
    /// `extensions`: as in "png;jpg", or "*".
    pub fn show_open_file_dialog(
        &mut self,
        asker: FileAsker,
        filter_name: &str,
        extensions: &str,
    ) -> bool {
        self.window.as_deref().is_some_and(|window| {
            let answer = self.state.dialog.clone();
            window.show_open_file_dialog(filter_name, extensions, asker, answer);
            true
        })
    }
    /// From the dialog of `show_open_file_dialog`.
    pub fn take_picked_files(&mut self, asker: FileAsker) -> Vec<String> {
        let mut answer = self
            .state
            .dialog
            .lock()
            .unwrap_or_else(PoisonError::into_inner);
        answer.picked.remove(&asker).unwrap_or_default()
    }
    /// False without a window, as `show_open_file_dialog`.
    pub fn show_open_folder_dialog(&mut self) -> bool {
        self.window.as_deref().is_some_and(|window| {
            window.show_open_folder_dialog(self.state.dialog.clone());
            true
        })
    }
    pub fn take_picked_folder(&mut self) -> Option<String> {
        self.state
            .dialog
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .picked_folder
            .take()
    }
    /// Of a dialog for files or for a folder.
    pub fn take_open_file_dialog_error(&mut self) -> Option<String> {
        self.state
            .dialog
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .error
            .take()
    }

    pub fn inspect(&self) -> Json {
        json_object! {
            "mode": self.config.mode.name(),
            "gamepad_connected": self.window.as_deref().is_some_and(|window| window.gamepads.any_connected()),
            "width": self.state.width,
            "height": self.state.height,
            "maximized": self.window.as_deref().map_or(self.config.window.maximized, Window::is_maximized),
            "last_polled_tick": self.last_polled_tick,
            "quit_requested": self.state.quit_requested,
            "mouse_locked": self.is_mouse_locked(),
        }
    }
}

/// A bottom-up bitmap, or `None` when the bytes are not an image of this size.
pub fn encode_bmp_rgb24(width: u32, height: u32, rgba8: &[u8]) -> Option<Vec<u8>> {
    const HEADER_BYTES: u32 = 14 + 40;
    const PIXELS_PER_METER: u32 = 2835;
    let limits = 1..=32768;
    if !limits.contains(&width)
        || !limits.contains(&height)
        || rgba8.len() as u64 != u64::from(width) * u64::from(height) * 4
    {
        return None;
    }
    let row_bytes = (width * 3).next_multiple_of(4);
    let pixel_bytes = row_bytes * height;
    let mut bmp = Vec::with_capacity((HEADER_BYTES + pixel_bytes) as usize);
    bmp.extend(b"BM");
    for number in [
        HEADER_BYTES + pixel_bytes,
        0,
        HEADER_BYTES,
        40,
        width,
        height,
    ] {
        bmp.extend(number.to_le_bytes());
    }
    for number in [1_u16, 24] {
        bmp.extend(number.to_le_bytes());
    }
    for number in [0, pixel_bytes, PIXELS_PER_METER, PIXELS_PER_METER, 0, 0] {
        bmp.extend(number.to_le_bytes());
    }
    let (pixels, _) = rgba8.as_chunks::<4>();
    for row in pixels.rchunks(width as usize) {
        bmp.extend(
            row.iter()
                .flat_map(|[red, green, blue, _]| [*blue, *green, *red]),
        );
        bmp.resize(bmp.len() + (row_bytes - width * 3) as usize, 0);
    }
    Some(bmp)
}
