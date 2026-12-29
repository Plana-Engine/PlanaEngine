use std::sync::{Arc, Mutex, PoisonError};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::math::Vec2;
use raw_window_handle::{
    DisplayHandle, HandleError, HasDisplayHandle, HasWindowHandle, WindowHandle,
};
use sdl3::dialog::{
    DialogCallback, DialogError, DialogFileFilter, show_open_file_dialog, show_open_folder_dialog,
};
use sdl3::event::{Event, WindowEvent};
use sdl3::iostream::IOStream;
use sdl3::keyboard::{Mod, Scancode};
use sdl3::mouse::{Cursor, SystemCursor};
use sdl3::pixels::PixelFormat;
use sdl3::rect::Rect;
use sdl3::surface::Surface;
use sdl3::video::{FlashOperation, FullscreenType, WindowFlags, WindowPos};
use sdl3::{EventPump, Sdl, VideoSubsystem};
use send_wrapper::SendWrapper;

use super::gamepads::Gamepads;
use super::keys::{edits_text, key_of, key_of_mouse_button, read_key_label};
use super::{
    ClipboardImage, DialogAnswer, FileAsker, State, TextInputState, WindowDescription,
    WindowPlacement, WindowSafeArea, sdl_calls,
};
use crate::disk::path_text;
use crate::held::Held;
use plana_core::input::{InputFrame, KeyCode, KeySet, PointerShape, TextEdit};

pub struct Window {
    pub gamepads: Gamepads,
    pub mouse_locked: bool,
    handle: sdl3::video::Window,
    /// Where the window goes when it leaves the maximized state.
    unmaximized: WindowPlacement,
    drop_position: Vec2,
    /// SDL shows the arrow again when this is dropped.
    cursor: Option<Cursor>,
    events: EventPump,
    video: VideoSubsystem,
    sdl: Sdl,
}

/// The window for the renderer to draw into. It stays open while this lives. Use and drop it on the thread of the window.
#[derive(Clone)]
pub struct DrawableWindow(Arc<SendWrapper<Held<sdl3::video::Window>>>);

impl HasWindowHandle for DrawableWindow {
    fn window_handle(&self) -> std::result::Result<WindowHandle<'_>, HandleError> {
        self.0.window_handle()
    }
}

impl HasDisplayHandle for DrawableWindow {
    fn display_handle(&self) -> std::result::Result<DisplayHandle<'_>, HandleError> {
        self.0.display_handle()
    }
}

#[cfg(windows)]
pub fn clipboard_files() -> Vec<String> {
    // SDL gives only text and pictures of it. An error means that no files were copied.
    clipboard_win::get_clipboard(clipboard_win::formats::FileList).unwrap_or_default()
}
/// Elsewhere copied files come with their paths as text.
#[cfg(not(windows))]
pub fn clipboard_files() -> Vec<String> {
    Vec::new()
}

fn read_bmp(bmp: &[u8]) -> std::result::Result<ClipboardImage, sdl3::Error> {
    let picture = Surface::load_bmp_rw(&mut IOStream::from_bytes(bmp)?)?;
    let picture = picture.convert_format(PixelFormat::RGBA32)?;
    let row_bytes = picture.width() as usize * 4;
    let rgba8 = picture.with_lock(|bytes| {
        let rows = bytes.chunks(picture.pitch() as usize);
        rows.flat_map(|row| &row[..row_bytes]).copied().collect()
    });
    Ok(ClipboardImage::Pixels {
        width: picture.width(),
        height: picture.height(),
        rgba8,
    })
}

fn device_lost(message: String) -> Error {
    Error::new(ErrorCode::DeviceLost, message)
}

impl Window {
    pub fn open(description: &WindowDescription, state: &mut State) -> Result<Self> {
        // Without this Windows draws the unfinished Hangul in its own box and sends no text editing events.
        sdl3::hint::set("SDL_IME_IMPLEMENTED_UI", "composition");
        // The click that brings the window to the front also does what it points at.
        sdl3::hint::set("SDL_MOUSE_FOCUS_CLICKTHROUGH", "1");
        let no_video =
            |error: sdl3::Error| device_lost(format!("SDL video did not start: {error}"));
        let sdl = sdl3::init().map_err(no_video)?;
        let video = sdl.video().map_err(no_video)?;
        let events = sdl.event_pump().map_err(no_video)?;
        let gamepads = sdl
            .gamepad()
            .inspect_err(|error| log::warn!("Gamepads are not available: {error}"))
            .ok();

        let mut flags = WindowFlags::empty();
        flags.set(WindowFlags::RESIZABLE, description.resizable);
        flags.set(
            WindowFlags::MAXIMIZED,
            description.maximized && !description.hidden,
        );
        flags.set(WindowFlags::HIDDEN, description.hidden);
        let window = video
            .window(&description.title, description.width, description.height)
            .set_flags(flags)
            .build()
            .map_err(|error| device_lost(format!("the window cannot be created: {error}")))?;

        let mut opened = Self {
            gamepads: Gamepads::new(gamepads),
            mouse_locked: false,
            handle: window,
            unmaximized: WindowPlacement::default(),
            drop_position: Vec2::ZERO,
            cursor: None,
            events,
            video,
            sdl,
        };
        opened.read_unmaximized_placement();
        opened.read_pixel_size(state);
        Ok(opened)
    }

    fn read_pixel_size(&self, state: &mut State) {
        (state.width, state.height) = if self.handle.is_minimized() {
            (0, 0)
        } else {
            self.handle.size_in_pixels()
        };
    }

    fn release_held_input(&mut self, state: &mut State) {
        state.keyboard_mouse_down = KeySet::default();
        self.gamepads.release_all();
        self.sdl.mouse().capture(false);
        self.unlock_mouse();
    }

    pub fn poll(&mut self, state: &mut State, frame: &mut InputFrame) {
        self.gamepads.clear_key_changes();
        while let Some(event) = self.events.poll_event() {
            self.handle(event, state, frame);
        }
        frame.window_focused = self.has_focus();
        state.gamepad_down =
            self.gamepads
                .read(frame, frame.window_focused, state.local_player_count);
    }

    fn handle(&mut self, event: Event, state: &mut State, frame: &mut InputFrame) {
        match event {
            Event::Quit { .. }
            | Event::Window {
                win_event: WindowEvent::CloseRequested,
                ..
            } => state.request_close(),
            Event::Window { win_event, .. } => self.handle_window(&win_event, state, frame),
            // SDL also sends these for what was already connected at start.
            Event::GamepadAdded { which, .. } => self.gamepads.connect(which),
            Event::GamepadRemoved { which, .. } => self.gamepads.disconnect(which, frame),
            Event::JoyDeviceAdded { which, .. } => self.gamepads.log_if_not_gamepad(which),
            Event::GamepadButtonDown { which, button, .. } => {
                self.gamepads.record_button(which, button, true, frame);
            }
            Event::GamepadButtonUp { which, button, .. } => {
                self.gamepads.record_button(which, button, false, frame);
            }
            Event::GamepadAxisMotion { which, value, .. } => {
                self.gamepads.record_axis(which, value);
            }

            Event::KeyDown {
                scancode: Some(scancode),
                keymod,
                repeat,
                ..
            } => {
                if scancode == Scancode::PrintScreen && !repeat {
                    state.screenshot_key_pressed = true;
                }
                let alt = keymod.intersects(Mod::LALTMOD | Mod::RALTMOD);
                if scancode == Scancode::Return && alt && !state.full_screen_key_off {
                    if !repeat {
                        self.set_full_screen(!self.is_full_screen());
                    }
                } else if let Some(key) = key_of(scancode) {
                    press_key(key, keymod, repeat, state, frame);
                }
            }
            Event::KeyUp {
                scancode: Some(scancode),
                ..
            } => {
                if let Some(key) = key_of(scancode) {
                    state.keyboard_mouse_down.remove(key);
                    frame.keys.record(key, false);
                }
            }
            Event::TextInput { text, .. } if state.text_input_on => state.text.type_text(&text),
            Event::TextEditing { text, .. } if state.text_input_on => state.text.composition = text,

            Event::MouseMotion {
                x, y, xrel, yrel, ..
            } => {
                state.pointer_position = Some(Vec2::new(x, y));
                frame.look_delta += Vec2::new(xrel, yrel);
            }
            Event::MouseWheel { y, .. } => frame.scroll_delta += y,
            Event::MouseButtonDown { mouse_btn, .. } => {
                self.record_mouse_button(mouse_btn, true, state, frame);
            }
            Event::MouseButtonUp { mouse_btn, .. } => {
                self.record_mouse_button(mouse_btn, false, state, frame);
            }

            Event::DropPosition { x, y, .. } => self.drop_position = Vec2::new(x, y),
            Event::DropFile { filename, .. } => {
                // The system holds back the motion while a file is dragged.
                state.pointer_position = Some(self.drop_position);
                state.opened_files.push(filename);
            }
            _ => {}
        }
    }

    fn handle_window(&mut self, event: &WindowEvent, state: &mut State, frame: &mut InputFrame) {
        match event {
            WindowEvent::Minimized => {
                (state.width, state.height) = (0, 0);
                self.release_held_input(state);
            }
            WindowEvent::Maximized | WindowEvent::Restored | WindowEvent::PixelSizeChanged(..) => {
                (state.width, state.height) = self.handle.size_in_pixels();
            }
            WindowEvent::FocusLost => {
                self.release_held_input(state);
                frame.focus_lost = true;
            }
            WindowEvent::MouseLeave => state.pointer_position = None,
            _ => {}
        }
    }

    fn record_mouse_button(
        &mut self,
        button: sdl3::mouse::MouseButton,
        down: bool,
        state: &mut State,
        frame: &mut InputFrame,
    ) {
        if let Some(key) = key_of_mouse_button(button) {
            state.keyboard_mouse_down.set(key, down);
            frame.keys.record(key, down);
        }
        let held = state.keyboard_mouse_down;
        self.sdl
            .mouse()
            .capture(held.contains(KeyCode::MouseLeft) || held.contains(KeyCode::MouseRight));
    }

    pub fn drawable(&self) -> Option<DrawableWindow> {
        // Without a screen SDL gives no handle for a surface.
        let driver = self.handle.subsystem().current_video_driver();
        let is_shown = !["dummy", "offscreen"].contains(&driver);
        is_shown.then(|| DrawableWindow(Arc::new(SendWrapper::new(Held::new(self.handle.clone())))))
    }

    pub fn safe_area(&self, state: &State) -> WindowSafeArea {
        let Ok(safe) = self.handle.safe_area() else {
            return WindowSafeArea::default();
        };
        let density = self.handle.pixel_density();
        let to_pixels = |points: i64| (points as f32 * density).round().max(0.0) as u32;
        let (left, top) = (i64::from(safe.x()), i64::from(safe.y()));
        WindowSafeArea {
            left_pixels: to_pixels(left),
            top_pixels: to_pixels(top),
            right_pixels: state
                .width
                .saturating_sub(to_pixels(left + i64::from(safe.width()))),
            bottom_pixels: state
                .height
                .saturating_sub(to_pixels(top + i64::from(safe.height()))),
        }
    }

    pub fn lock_mouse(&mut self) -> bool {
        let mouse = self.sdl.mouse();
        mouse.set_relative_mouse_mode(&self.handle, true);
        self.mouse_locked |= mouse.relative_mouse_mode(&self.handle);
        self.mouse_locked
    }
    pub fn show_pointer(&self, shown: bool) {
        let mouse = self.sdl.mouse();
        if mouse.is_cursor_showing() != shown {
            mouse.show_cursor(shown);
        }
    }
    pub fn set_pointer_shape(&mut self, shape: PointerShape) {
        let system = match shape {
            PointerShape::Arrow => SystemCursor::Arrow,
            PointerShape::ResizeAcross => SystemCursor::SizeWE,
            PointerShape::ResizeDown => SystemCursor::SizeNS,
        };
        match Cursor::from_system(system) {
            Ok(cursor) => {
                cursor.set();
                self.cursor = Some(cursor);
            }
            Err(error) => {
                log::warn!("The system has no pointer for {shape:?}: {error}");
                self.cursor = None;
            }
        }
    }
    pub fn unlock_mouse(&mut self) {
        if self.mouse_locked {
            let mouse = self.sdl.mouse();
            mouse.set_relative_mouse_mode(&self.handle, false);
            self.mouse_locked = mouse.relative_mouse_mode(&self.handle);
            if self.mouse_locked {
                log::warn!("The window keeps the mouse: {}", sdl3::get_error());
            }
        }
    }

    pub fn has_focus(&self) -> bool {
        self.handle.has_input_focus()
    }
    pub fn raise(&mut self) {
        if self.handle.is_minimized() {
            self.handle.restore();
        }
        self.handle.raise();
    }
    pub fn flash(&mut self) {
        // Only for attention: where it does not work, nothing is lost.
        _ = self.handle.flash(FlashOperation::UntilFocused);
    }
    pub fn set_title(&mut self, title: &str) {
        _ = self.handle.set_title(&title.replace('\0', ""));
    }
    pub fn is_maximized(&self) -> bool {
        self.handle.is_maximized()
    }

    fn read_unmaximized_placement(&mut self) {
        let ((x, y), (width, height)) = (self.handle.position(), self.handle.size());
        self.unmaximized = WindowPlacement {
            x,
            y,
            width: width as i32,
            height: height as i32,
            maximized: false,
        };
    }

    pub fn placement(&mut self) -> Option<WindowPlacement> {
        let flags = WindowFlags::from_bits_retain(self.handle.window_flags().0);
        if flags.intersects(WindowFlags::MINIMIZED | WindowFlags::FULLSCREEN | WindowFlags::HIDDEN)
        {
            return None;
        }
        let maximized = self.is_maximized();
        if !maximized {
            self.read_unmaximized_placement();
        }
        Some(WindowPlacement {
            maximized,
            ..self.unmaximized
        })
    }

    pub fn set_placement(&mut self, asked: WindowPlacement) {
        if asked.maximized && self.is_maximized() {
            self.unmaximized = asked;
            return;
        }
        self.handle.restore();
        self.place(asked);
        if asked.maximized {
            self.handle.maximize();
        }
    }

    /// The usable part of the display that holds the middle of the window, or of the nearest one.
    fn find_room(&self, asked: WindowPlacement) -> Option<Rect> {
        let middle = (
            asked.x.saturating_add(asked.width / 2),
            asked.y.saturating_add(asked.height / 2),
        );
        let outside = |value: i32, start: i32, length: u32| {
            let end = i64::from(start) + i64::from(length) - 1;
            (i64::from(start) - i64::from(value))
                .max(i64::from(value) - end)
                .max(0)
        };
        let distance = |bounds: &Rect| {
            let x = outside(middle.0, bounds.x(), bounds.width());
            let y = outside(middle.1, bounds.y(), bounds.height());
            x.saturating_mul(x).saturating_add(y.saturating_mul(y))
        };
        let displays = self.video.displays().ok()?;
        let bounded = displays
            .into_iter()
            .filter_map(|display| Some((distance(&display.get_bounds().ok()?), display)));
        bounded
            .min_by_key(|(distance, _)| *distance)?
            .1
            .get_usable_bounds()
            .ok()
    }

    fn place(&mut self, asked: WindowPlacement) {
        let Some(room) = self.find_room(asked) else {
            return;
        };
        let (top, left, bottom, right) = self.handle.border_size().unwrap_or_default();
        let [top, left, bottom, right] = [top, left, bottom, right].map(i32::from);
        let (room_width, room_height) = (room.width() as i32, room.height() as i32);
        let width = asked.width.min(room_width - left - right).max(1);
        let height = asked.height.min(room_height - top - bottom).max(1);
        let x = asked
            .x
            .min(room.x() + room_width - right - width)
            .max(room.x() + left);
        let y = asked
            .y
            .min(room.y() + room_height - bottom - height)
            .max(room.y() + top);
        self.unmaximized = WindowPlacement {
            x,
            y,
            width,
            height,
            maximized: false,
        };
        _ = self.handle.set_size(width as u32, height as u32);
        self.handle
            .set_position(WindowPos::Positioned(x), WindowPos::Positioned(y));
    }

    pub fn set_smallest_size(&mut self, width: u32, height: u32) {
        _ = self.handle.set_minimum_size(width, height);
    }
    pub fn display_scale(&self) -> f32 {
        // 0 when SDL cannot tell.
        let scale = self.handle.display_scale();
        if scale > 0.0 { scale } else { 1.0 }
    }
    pub fn set_full_screen(&mut self, full_screen: bool) {
        if let Err(error) = self.handle.set_fullscreen(full_screen) {
            log::warn!(
                "The window could not {} full screen: {error}",
                if full_screen { "enter" } else { "leave" }
            );
        }
    }
    pub fn is_full_screen(&self) -> bool {
        self.handle.fullscreen_state() != FullscreenType::Off
    }

    pub fn copy_image(&self, bmp: Vec<u8>, png: Vec<u8>) -> Result<()> {
        sdl_calls::offer_image(&self.video, bmp, png).map_err(|error| {
            Error::new(
                ErrorCode::IoFailed,
                format!("SDL_SetClipboardData failed: {error}"),
            )
        })
    }
    pub fn clipboard_image(&self) -> Option<ClipboardImage> {
        if let Some(png) = sdl_calls::clipboard_bytes(&self.video, c"image/png") {
            return Some(ClipboardImage::Png(png));
        }
        let bmp = sdl_calls::clipboard_bytes(&self.video, c"image/bmp")?;
        read_bmp(&bmp)
            .inspect_err(|error| {
                log::warn!("The picture on the clipboard is not readable: {error}");
            })
            .ok()
    }
    pub fn clipboard_text(&self) -> String {
        self.video.clipboard().clipboard_text().unwrap_or_default()
    }
    pub fn set_clipboard_text(&self, text: &str) {
        if let Err(error) = self
            .video
            .clipboard()
            .set_clipboard_text(&text.replace('\0', ""))
        {
            log::warn!("The text could not be copied: {error}");
        }
    }

    pub fn set_text_input(&self, asked: &TextInputState, was_on: bool) {
        let text_input = self.video.text_input();
        if let Some(area) = &asked.area {
            let (min, size) = (area.min_pixels, area.size_pixels);
            let rect = Rect::new(min.x as i32, min.y as i32, size.x as u32, size.y as u32);
            text_input.set_rect(&self.handle, rect, area.caret_offset_pixels as i32);
        }
        if asked.drop_composition {
            sdl_calls::clear_composition(&self.handle);
        }
        match (was_on, asked.area.is_some()) {
            (false, true) => text_input.start(&self.handle),
            (true, false) => text_input.stop(&self.handle),
            _ => {}
        }
    }

    pub(super) fn show_open_file_dialog(
        &self,
        filter_name: &str,
        extensions: &str,
        asker: FileAsker,
        answer: Arc<Mutex<DialogAnswer>>,
    ) {
        let lock = |answer: &Arc<Mutex<DialogAnswer>>, change: &dyn Fn(&mut DialogAnswer)| {
            change(&mut answer.lock().unwrap_or_else(PoisonError::into_inner));
        };
        let kept = answer.clone();
        let filters = [DialogFileFilter {
            name: filter_name,
            pattern: extensions,
        }];
        let shown = show_open_file_dialog(
            &filters,
            None::<&str>,
            true,
            &self.handle,
            Box::new(move |files, _| {
                lock(&answer, &|answer| match &files {
                    Ok(files) => {
                        let files = files.iter().map(|file| file.to_string_lossy().into_owned());
                        answer.picked.entry(asker).or_default().extend(files);
                    }
                    Err(DialogError::Canceled) => {}
                    Err(error) => answer.error = Some(error.to_string()),
                });
            }),
        );
        if let Err(error) = shown {
            lock(&kept, &|answer| answer.error = Some(error.to_string()));
        }
    }

    pub(super) fn show_open_folder_dialog(&self, answer: Arc<Mutex<DialogAnswer>>) {
        let take: DialogCallback = Box::new(move |folders, _| {
            let mut answer = answer.lock().unwrap_or_else(PoisonError::into_inner);
            match folders {
                Ok(folders) => {
                    answer.picked_folder = folders.first().map(|folder| path_text(folder));
                }
                Err(DialogError::Canceled) => {}
                Err(error) => answer.error = Some(error.to_string()),
            }
        });
        show_open_folder_dialog(None::<&str>, false, &self.handle, take);
    }
}

fn press_key(key: KeyCode, held: Mod, repeat: bool, state: &mut State, frame: &mut InputFrame) {
    let label = read_key_label(key);
    if state.text_input_on && edits_text(label) {
        state.text.edits.push(TextEdit::Key {
            key: label,
            shift: held.intersects(Mod::LSHIFTMOD | Mod::RSHIFTMOD),
            control: held.intersects(Mod::LCTRLMOD | Mod::RCTRLMOD | Mod::LGUIMOD | Mod::RGUIMOD),
            alt: held.intersects(Mod::LALTMOD | Mod::RALTMOD),
        });
    }
    state.keyboard_mouse_down.insert(key);
    if !repeat {
        frame.keys.record(key, true);
        if !key.is_modifier() {
            frame.down_at_press = Some(state.keyboard_mouse_down);
        }
    }
}
