//! Draws a picture while the game goes on with the next frame.

use std::cell::{OnceCell, RefCell};
use std::sync::Arc;
use std::sync::mpsc::{Receiver, Sender, channel};
use std::thread::JoinHandle;
use std::time::{Duration, Instant};

use plana_asset::asset_manager::AssetManager;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::sections::{self, SectionTime};
use plana_core::ui_draw::UiDrawList;
use plana_core::workers;
use plana_render::Renderer;
use plana_render::scene::RenderScene;
use plana_rhi::WindowSurface;

/// Everything that a picture is drawn from.
pub(super) struct PictureOrder {
    pub scene: RenderScene,
    pub assets: Arc<AssetManager>,
    pub size: (u32, u32),
    /// What the tools draw over the window, with the game in it.
    pub tools: Option<Arc<UiDrawList>>,
    pub window: Option<WindowSurface>,
    pub window_size: (u32, u32),
}

impl PictureOrder {
    fn draw(mut self, renderer: &mut Renderer) -> ShownPicture {
        let drawn = sections::time("render.draw", || {
            renderer.draw(&self.scene, &self.assets, self.size)
        });
        let start = Instant::now();
        let result =
            drawn.and_then(|()| sections::time("render.show_picture", || self.show(renderer)));
        ShownPicture {
            scene: self.scene,
            window: self.window,
            result,
            showing: start.elapsed(),
        }
    }

    fn show(&mut self, renderer: &mut Renderer) -> Result<()> {
        if let Some(tools) = &self.tools {
            renderer.draw_window(tools, self.window_size)?;
        }
        let window = self.window.as_mut();
        renderer.end_frame(window.map(|window| (window, self.window_size)))
    }
}

/// What is left of an order.
pub(super) struct ShownPicture {
    pub scene: RenderScene,
    pub window: Option<WindowSurface>,
    pub result: Result<()>,
    /// Most of it is waiting for the graphics card and the screen.
    showing: Duration,
}

struct Drawn {
    renderer: Box<Renderer>,
    picture: ShownPicture,
    sections: Vec<SectionTime>,
}

/// The renderer with the thread that it draws on. Whoever asks for the renderer waits for the picture that it is at.
pub(super) struct RenderThread {
    here: OnceCell<Box<Renderer>>,
    /// Its result was not looked at yet.
    shown: RefCell<Option<(ShownPicture, Vec<SectionTime>)>>,
    orders: Option<Sender<(Box<Renderer>, PictureOrder)>>,
    drawn: Receiver<Drawn>,
    thread: Option<JoinHandle<()>>,
    /// How long the last frames waited for their picture in all, in turn.
    waits: [Duration; 8],
    taken: usize,
    waited_ahead: Duration,
}

impl RenderThread {
    pub fn start(renderer: Renderer) -> Result<Self> {
        let (orders, ordered) = channel::<(Box<Renderer>, PictureOrder)>();
        let (sender, drawn) = channel();
        let work = move || {
            workers::go_first();
            for (mut renderer, order) in ordered {
                let picture = order.draw(&mut renderer);
                let done = Drawn {
                    renderer,
                    picture,
                    sections: sections::take(),
                };
                if sender.send(done).is_err() {
                    return;
                }
            }
        };
        let thread = std::thread::Builder::new().name("render".to_owned());
        let thread = thread.spawn(work).map_err(|error| {
            Error::new(
                ErrorCode::Internal,
                format!("the thread that draws did not start: {error}"),
            )
        })?;
        Ok(Self {
            here: OnceCell::from(Box::new(renderer)),
            shown: RefCell::new(None),
            orders: Some(orders),
            drawn,
            thread: Some(thread),
            waits: Default::default(),
            taken: 0,
            waited_ahead: Duration::ZERO,
        })
    }

    fn take_in(&self, drawn: Drawn) -> Box<Renderer> {
        *self.shown.borrow_mut() = Some((drawn.picture, drawn.sections));
        drawn.renderer
    }

    pub fn renderer(&self) -> &Renderer {
        self.here.get_or_init(|| {
            let drawn = sections::wait_for(
                "render.wait_for_picture",
                &["render.draw", "render.show_picture"],
                || self.drawn.recv(),
            );
            self.take_in(drawn.expect("the thread that draws panicked"))
        })
    }

    pub fn renderer_mut(&mut self) -> &mut Renderer {
        self.renderer();
        self.here.get_mut().expect("it was waited for")
    }

    /// Lets the game go on meanwhile.
    pub fn draw(&mut self, order: PictureOrder) {
        self.renderer();
        let (Some(renderer), Some(orders)) = (self.here.take(), &self.orders) else {
            return;
        };
        let sent = orders.send((renderer, order));
        assert!(sent.is_ok(), "the thread that draws panicked");
    }

    pub fn draw_here(&mut self, order: PictureOrder) {
        let picture = order.draw(self.renderer_mut());
        *self.shown.get_mut() = Some((picture, Vec::new()));
    }

    /// Waits for the picture that is being drawn. `None` when the last one was taken already.
    pub fn take_shown(&mut self) -> Option<(ShownPicture, Vec<SectionTime>)> {
        let start = Instant::now();
        self.renderer();
        let shown = self.shown.get_mut().take()?;
        let waited = start.elapsed() + std::mem::take(&mut self.waited_ahead);
        self.waits[self.taken % self.waits.len()] = waited.min(shown.0.showing);
        self.taken += 1;
        Some(shown)
    }

    /// When the screen or the graphics card sets the pace, the game would read its input and then wait. It waits first,
    /// so that the picture shows newer input, and only as long as every one of the last frames did: this one may have
    /// more to calculate.
    pub fn wait_before_input(&mut self) {
        let least = self.waits.iter().min().copied().unwrap_or_default();
        let ahead = least.saturating_sub(SPARE_TIME);
        if self.here.get().is_some() || ahead.is_zero() {
            return;
        }
        let start = Instant::now();
        let drawn = sections::time("render.wait_before_input", || {
            self.drawn.recv_timeout(ahead)
        });
        self.waited_ahead = start.elapsed();
        if let Ok(drawn) = drawn {
            self.here = OnceCell::from(self.take_in(drawn));
        }
    }
}

/// What a frame may take longer than the last one without being late.
const SPARE_TIME: Duration = Duration::from_millis(1);

impl Drop for RenderThread {
    fn drop(&mut self) {
        self.orders = None;
        if let Some(thread) = self.thread.take() {
            // One that panicked has said so.
            let _ = thread.join();
        }
    }
}
