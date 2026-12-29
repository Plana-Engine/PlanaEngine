//! The game's UI in a frame: it takes the input before the game does, and shows what the game's world holds then.

use std::rc::Rc;
use std::sync::Arc;

use log::{error, info};
use plana_asset::asset_manager::AssetManager;
use plana_core::error::Result;
use plana_core::input::{InputFrame, KeyCode, KeySet};
use plana_core::math::Vec2;
use plana_core::reflect::{FieldFilter, Reflect};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::wants_mouse_lock;
use plana_gameplay::ui::{UiActionNames, UiActionRequest};
use plana_platform::file_system::FileSystem;
use plana_platform::platform::{Platform, TextInputState};
use plana_render::camera::Camera as RenderCamera;
use plana_render_extract::render_camera;
use plana_ui::resources::{
    UiCamera, UiDirection, UiInput, UiInputResult, UiRequestedAction, UiSafeArea, UiScale,
    UiViewport,
};
use plana_ui::{UiFrame, UiWorld, UiWorldConfig, pick_start_language};
use plana_world::components::SoundPlayRequest;
use plana_world::draw_pose::DrawnCamera;
use plana_world::input::actions::{
    InputActionName as _, InputAxisName as _, InputBindingsParams, PointerState, UI_INPUT_CONTEXT,
    UiInputAction, UiInputAxis,
};
use plana_world::input::player_keys::{ControlSettingsRequest, bindings_in_use};
use plana_world::input::prompts::InputDeviceKind;
use plana_world::world::{Request, World};

use super::Runtime;
use super::frame::FrameSpan;
use super::graphics::{LETTERS, UiImages, UiTextures};
use super::input::InputOwner;
use super::ui_text_input::{add_text_input, text_input_state};
use super::ui_videos::UiVideos;
use crate::config::UiConfig;

/// Where in the window the game is shown, in parts of the window's size.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct GameViewArea {
    pub min: Vec2,
    pub size: Vec2,
}
impl Default for GameViewArea {
    fn default() -> Self {
        Self {
            min: Vec2::ZERO,
            size: Vec2::splat(1.0),
        }
    }
}

pub(super) struct GameUi {
    pub world: UiWorld,
    pub textures: UiTextures,
    pub videos: UiVideos,
    /// `None` while the window shows no game.
    view_area: Option<GameViewArea>,
    /// The last one there was, which keeps the size of the pictures.
    last_view_area: GameViewArea,
    takes_all_input: bool,
    pointer_is_over_ui: bool,
    edits_text: bool,
    /// Pressed on the UI, so the game does not see them held or let go either.
    taken_keys: KeySet,
}

fn start_ui_world(
    config: &UiConfig,
    files: &Arc<FileSystem>,
    assets: &Arc<AssetManager>,
    os_languages: &[String],
    images: UiImages,
) -> Result<UiWorld> {
    let assets = assets.clone();
    let mut ui = UiWorld::new(UiWorldConfig {
        resolve_image: Some(Box::new(move |path| images.read(&assets, path))),
        default_language: config.default_language.clone(),
        ..UiWorldConfig::new(Rc::new(files.clone()))
    })?;
    ui.set_glyph_atlas_texture(LETTERS);
    if let Some(scale) = ui.world_mut().resource_mut::<UiScale>() {
        scale.reference_width_pixels = config.reference_width_pixels as f32;
        scale.reference_height_pixels = config.reference_height_pixels as f32;
    }
    match ui.load_styles() {
        Err(problem) => error!(
            "UI styles did not load: {}; no screen that uses a style opens",
            problem.message
        ),
        Ok(problems) => {
            for problem in problems {
                let problem = problem.message;
                error!("UI styles: {problem}; a screen that uses a wrong style does not open");
            }
        }
    }
    let (language, source) = pick_start_language(
        config.language.as_deref(),
        os_languages,
        &config.languages,
        &config.default_language,
    );
    info!("UI language '{language}' ({source:?})");
    if let Err(problem) = ui.set_language(language) {
        let problem = problem.message;
        error!("UI language '{language}': {problem}; texts show their keys");
    }
    Ok(ui)
}

impl GameUi {
    pub fn new(
        config: &UiConfig,
        files: &Arc<FileSystem>,
        assets: &Arc<AssetManager>,
        game: &World,
        platform: &Platform,
    ) -> Result<Self> {
        let os_languages = platform.preferred_languages();
        let textures = UiTextures::default();
        let images = textures.images.clone();
        let mut ui = Self {
            world: start_ui_world(config, files, assets, &os_languages, images)?,
            textures,
            videos: UiVideos::default(),
            view_area: Some(GameViewArea::default()),
            last_view_area: GameViewArea::default(),
            takes_all_input: false,
            pointer_is_over_ui: false,
            edits_text: false,
            taken_keys: KeySet::default(),
        };
        ui.follow_game(game);
        Ok(ui)
    }

    /// Takes the actions of a game whose world was made anew. The mixer is a new one too, so videos start again.
    pub fn follow_game(&mut self, game: &World) {
        if let Some(actions) = game.resource::<UiActionNames>() {
            self.world.set_actions(actions.infos());
        }
        self.videos = UiVideos::default();
    }

    pub fn set_text_input(&mut self, platform: &mut Platform, asked: &TextInputState) {
        let edits_text = asked.area.is_some();
        if edits_text || self.edits_text {
            platform.set_text_input(asked);
        }
        self.edits_text = edits_text;
    }

    /// A key that was let go, or pressed once more, is the game's again.
    fn return_keys(&mut self, input: &InputFrame) {
        let mut held_or_let_go = input.keys.down;
        held_or_let_go.add_all(input.keys.released);
        let gone = self.taken_keys.without(held_or_let_go);
        self.taken_keys = self.taken_keys.without(gone).without(input.keys.pressed);
    }

    pub fn drop_input(&mut self, platform: &mut Platform) {
        self.world.handle_input(UiInput::default());
        self.takes_all_input = false;
        self.pointer_is_over_ui = false;
        self.set_text_input(platform, &TextInputState::default());
    }
}

/// What the pointer does on a UI, where it is there at all.
pub fn pointer_input(input: &InputFrame, pointer_pixels: Option<Vec2>) -> UiInput {
    UiInput {
        pointer_pixels,
        pointer_pressed: input.was_key_pressed(KeyCode::MouseLeft),
        pointer_down: input.is_key_down(KeyCode::MouseLeft),
        pointer_released: input.was_key_released(KeyCode::MouseLeft) && !input.focus_lost,
        pointer_extends: input.is_key_down(KeyCode::LeftShift)
            || input.is_key_down(KeyCode::RightShift),
        menu_pressed: input.was_key_pressed(KeyCode::MouseRight),
        focus_lost: input.focus_lost,
        wheel_steps: pointer_pixels.map_or(0.0, |_| input.scroll_delta),
        ..UiInput::default()
    }
}

fn direction_action(direction: UiDirection) -> UiInputAction {
    match direction {
        UiDirection::Up => UiInputAction::UiUp,
        UiDirection::Down => UiInputAction::UiDown,
        UiDirection::Left => UiInputAction::UiLeft,
        UiDirection::Right => UiInputAction::UiRight,
    }
}

fn read_ui_input(
    bindings: &InputBindingsParams,
    game_context: StringId,
    input: &InputFrame,
    pointer_pixels: Option<Vec2>,
) -> UiInput {
    let pressed =
        |action: UiInputAction| bindings.was_action_pressed(*UI_INPUT_CONTEXT, action.id(), input);
    let held =
        |action: UiInputAction| bindings.is_action_down(*UI_INPUT_CONTEXT, action.id(), input);
    UiInput {
        pressed_direction: UiDirection::find(|it| pressed(direction_action(it))),
        held_direction: UiDirection::find(|it| held(direction_action(it))),
        previous_tab_pressed: pressed(UiInputAction::UiPreviousTab),
        next_tab_pressed: pressed(UiInputAction::UiNextTab),
        scroll_speed: bindings.axis(*UI_INPUT_CONTEXT, UiInputAxis::UiScroll.id(), input),
        pressed_actions: bindings.pressed_actions(game_context, input).collect(),
        pressed_key: input.keys.pressed.iter().next(),
        confirm_pressed: pressed(UiInputAction::UiConfirm),
        cancel_pressed: pressed(UiInputAction::UiCancel),
        ..pointer_input(input, pointer_pixels)
    }
}

fn leave_unused_input(
    bindings: &InputBindingsParams,
    game_context: StringId,
    used: &UiInputResult,
    input: &mut InputFrame,
) {
    if used.pointer_used {
        input.consume_key_press(KeyCode::MouseLeft);
    }
    if used.wheel_used {
        input.scroll_delta = 0.0;
    }
    if used.navigation_used {
        for action in [
            UiInputAction::UiUp,
            UiInputAction::UiDown,
            UiInputAction::UiLeft,
            UiInputAction::UiRight,
            UiInputAction::UiConfirm,
            UiInputAction::UiPreviousTab,
            UiInputAction::UiNextTab,
        ] {
            bindings.consume_action_press(*UI_INPUT_CONTEXT, action.id(), input);
        }
    }
    if let Some(action) = used.shortcut_used {
        bindings.consume_action_press(game_context, action, input);
    }
}

impl Runtime {
    pub fn ui(&self) -> &UiWorld {
        &self.ui.world
    }
    pub fn ui_mut(&mut self) -> &mut UiWorld {
        &mut self.ui.world
    }

    /// For another UI over the game, that of the tools.
    pub fn ui_images(&self) -> UiImages {
        self.ui.textures.images.clone()
    }
    /// Changes when a UI has to ask for its images again.
    pub fn ui_image_revision(&self) -> u64 {
        self.assets.manifest_revision() + self.ui.textures.losses
    }

    pub fn set_game_view_area(&mut self, area: Option<GameViewArea>) {
        self.ui.view_area = area;
        self.ui.last_view_area = area.unwrap_or(self.ui.last_view_area);
    }
    pub fn window_size(&self) -> Vec2 {
        let (width, height) = (self.platform.window_width(), self.platform.window_height());
        Vec2::new(width as f32, height as f32)
    }
    /// The size of the game's pictures.
    pub fn game_view_size(&self) -> Vec2 {
        const SMALLEST_VIEW: f32 = 64.0;
        let window = self.window_size();
        let area = self.ui.last_view_area;
        if area == GameViewArea::default() {
            return window;
        }
        let size = area.size * window;
        Vec2::new(size.x.floor(), size.y.floor()).max(Vec2::splat(SMALLEST_VIEW))
    }
    /// The `InputFrame::pointer_position` over this pixel of the game's view.
    pub fn game_view_to_window(&self, view_pixels: Vec2) -> Vec2 {
        let area = self.ui.view_area.unwrap_or_default();
        let window = self.window_size();
        let view = self.game_view_size().max(Vec2::splat(1.0));
        area.min * window + view_pixels * (area.size * window / view)
    }
    fn pointer_in_game_view(&self, input: &InputFrame) -> Option<Vec2> {
        if self.platform.is_mouse_locked() && !input.for_game {
            return None;
        }
        let area = self.ui.view_area?;
        let window = self.window_size();
        let size = area.size * window;
        if size.x <= 0.0 || size.y <= 0.0 {
            return None;
        }
        Some((input.pointer_position? - area.min * window) * (self.game_view_size() / size))
    }

    /// The camera of the last drawn frame: the one the player aimed with.
    pub(super) fn drawn_camera(&self) -> Option<RenderCamera> {
        let drawn = self.world.resource::<DrawnCamera>()?;
        drawn
            .entity
            .filter(|camera| self.world.entities().is_alive(*camera))?;
        let view = self.game_view_size();
        Some(render_camera(
            &drawn.pose,
            &drawn.projection,
            view.x / view.y,
        ))
    }

    pub(super) fn find_pointer(&self, input: &InputFrame) -> Option<PointerState> {
        if self.viewer_camera().enabled || self.input_is_for_tools(input) {
            return None;
        }
        let pixels = self.pointer_in_game_view(input)?;
        let view = self.game_view_size();
        let is_inside = |place: f32, end: f32| (0.0..end).contains(&place);
        if !is_inside(pixels.x, view.x) || !is_inside(pixels.y, view.y) {
            return None;
        }
        let camera = self.drawn_camera()?;
        let share = pixels / view;
        let ray = camera.view_ray(Vec2::new(share.x * 2.0 - 1.0, 1.0 - share.y * 2.0));
        Some(PointerState {
            pixels,
            ray_origin: camera.world_origin + ray.origin_offset.as_dvec3(),
            ray_direction: ray.direction,
            over_ui: self.ui.pointer_is_over_ui,
        })
    }

    /// Takes out of the input what the UI used.
    pub(super) fn give_input_to_ui(&mut self, input: &mut InputFrame, span: FrameSpan) {
        self.ui.return_keys(input);
        // Clicks into a paused play would wait and all act when it goes on.
        let waits = self.simulation.paused && !input.injected && !input.for_game;
        if waits || self.keeps_input_from_game(input, span) || self.viewer_camera().enabled {
            self.ui.drop_input(&mut self.platform);
            return;
        }
        let bindings = bindings_in_use(&self.world);
        let pressed_before = input.keys.pressed;
        let context = self.input_context();
        let mut offered =
            read_ui_input(&bindings, context, input, self.pointer_in_game_view(input));
        offered.gamepad_in_use = self.input.device() == InputDeviceKind::Gamepad;
        let typed = self.platform.take_text_input();
        add_text_input(&self.platform, typed, &mut offered);
        add_text_input(&self.platform, input.text.clone(), &mut offered);

        let used = self.ui.world.handle_input(offered);
        self.ui
            .set_text_input(&mut self.platform, &text_input_state(&used));
        if let Some(copied) = &used.copied_text {
            self.platform.set_clipboard_text(copied);
        }
        self.platform.ask_pointer_shape(used.pointer_shape);
        self.ui.takes_all_input = used.all_input_used;
        self.ui.pointer_is_over_ui = used.pointer_over_ui;
        leave_unused_input(&bindings, context, &used, input);
        drop(bindings);
        self.ui
            .taken_keys
            .add_all(pressed_before.without(input.keys.pressed));
        if let Some((action, key)) = used.chosen_key {
            let request = ControlSettingsRequest {
                context,
                action,
                key,
            };
            self.send_ui_request(&request);
        }
        for action in used.actions {
            self.send_ui_action(action);
        }
        for cue in used.sounds {
            self.world.send_request(SoundPlayRequest {
                cue,
                ..SoundPlayRequest::default()
            });
        }
        if used.all_input_used {
            input.clear_controls();
        }
    }

    fn send_ui_request<R: Request + Reflect>(&mut self, request: &R) {
        // A replay sends the recorded ones itself.
        if self.replay.running().is_some() {
            return;
        }
        let fields = request.to_json(FieldFilter::Saved);
        if let Err(problem) = self.send_recorded_request(R::NAME, &fields) {
            error!("{} from the UI was not sent: {}", R::NAME, problem.message);
        }
    }

    pub(super) fn send_ui_action(&mut self, asked: UiRequestedAction) {
        self.send_ui_request(&UiActionRequest {
            action: asked.action,
            value: asked.value,
            text: asked.text,
            row: asked.row,
        });
    }

    pub(super) fn update_mouse_lock(&mut self, input: &mut InputFrame) {
        let owner = self.input.owner;
        let wants_lock = wants_mouse_lock(&self.world)
            && owner != InputOwner::Tools
            && !self.is_in_any_pause()
            && !self.ui.takes_all_input;
        let clicked = input.was_key_pressed(KeyCode::MouseLeft);
        if self.platform.is_mouse_locked() {
            if !wants_lock {
                self.platform.unlock_mouse();
            }
            return;
        }
        let may_lock = clicked || owner == InputOwner::GameInEditor;
        let locks = wants_lock && !input.for_game && may_lock && self.platform.lock_mouse();
        if locks && clicked {
            input.consume_key_press(KeyCode::MouseLeft);
            self.ui.taken_keys.insert(KeyCode::MouseLeft);
        }
    }

    /// A player with a gamepad does not see the pointer that the mouse left behind.
    pub(super) fn show_or_hide_pointer(&mut self) {
        let by_gamepad = self.input.device() == InputDeviceKind::Gamepad;
        let is_hidden = by_gamepad && self.input.owner != InputOwner::Tools;
        self.platform.show_pointer(!is_hidden);
    }

    pub(super) fn hide_keys_of_ui(&self, input: &mut InputFrame) {
        input.hide_held_keys(self.ui.taken_keys);
    }

    pub(super) fn update_ui(&mut self, delta_sec: f64) {
        if self.viewer_camera().enabled {
            self.stop_ui_videos();
            return;
        }
        let view = self.game_view_size();
        let safe_area = self.platform.window_safe_area();
        let camera = self.drawn_camera().map(|camera| UiCamera {
            position: camera.world_origin,
            relative_view_projection: camera.camera_relative_view_projection(),
        });
        let frame = UiFrame {
            delta_sec,
            display: UiViewport {
                width_pixels: view.x as u32,
                height_pixels: view.y as u32,
            },
            safe_area: UiSafeArea {
                left_pixels: safe_area.left_pixels as f32,
                top_pixels: safe_area.top_pixels as f32,
                right_pixels: safe_area.right_pixels as f32,
                bottom_pixels: safe_area.bottom_pixels as f32,
            },
            camera,
            image_revision: self.ui_image_revision(),
        };
        if let Err(problem) = self.ui.world.update(Some(&self.world), &frame) {
            error!("UI: {}", problem.message);
            return;
        }
        self.play_ui_videos();
    }
}
