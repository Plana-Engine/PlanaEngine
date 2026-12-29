//! The window that shows the page in `ui/`, for the installer and the launcher.

use std::borrow::Cow;
use std::ops::ControlFlow;
use std::path::Path;
use std::process::ExitCode;
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use rust_embed::RustEmbed;
use tao::dpi::{PhysicalPosition, PhysicalSize};
use tao::event::{Event, StartCause, WindowEvent};
use tao::event_loop::{ControlFlow as Flow, EventLoop, EventLoopBuilder, EventLoopProxy};
use tao::platform::run_return::EventLoopExtRunReturn as _;
use tao::platform::windows::WindowBuilderExtWindows as _;
use tao::window::{Window, WindowBuilder};
use wry::http::Response;
use wry::{WebContext, WebView, WebViewBuilder, WebViewBuilderExtWindows as _};

use crate::desktop::{
    WINDOW_CLASS, launcher_data_folder, on_browser_failure, open_in_shell, paint_text,
    round_corners, show_error,
};
use crate::page::PageAction;

pub const TITLE: &str = "프라나 엔진";
/// The size the page is drawn for, at 100% display scale.
const PAGE_WIDTH: f64 = 1280.0;
const PAGE_HEIGHT: f64 = 720.0;
const TICK: Duration = Duration::from_millis(100);
const PAGE_DEADLINE: Duration = Duration::from_secs(30);

#[derive(RustEmbed)]
#[folder = "ui"]
struct PageFiles;

#[derive(RustEmbed)]
#[folder = "fonts"]
#[include = "*.woff2"]
struct Fonts;

/// What the window shows and does.
pub trait Program {
    /// About ten times a second. `Break` closes the window.
    fn tick(&mut self, window: &Window) -> ControlFlow<()>;
    fn page(&self) -> Json;
    /// All but the actions of the window itself.
    fn act(&mut self, action: PageAction, window: &Window);
}

/// Returns once the window is closed, and says what is wrong if it could not open.
pub fn show_or_explain(program: &mut impl Program) -> ExitCode {
    let Err(error) = show(program) else {
        return ExitCode::SUCCESS;
    };
    if error.code == ErrorCode::NotFound {
        offer_webview2();
    } else {
        show_error(&format!("창을 열지 못했습니다: {error}"));
    }
    ExitCode::FAILURE
}

/// `NotFound` when this PC has no WebView2.
fn show(program: &mut impl Program) -> Result<()> {
    let failed = |error: &dyn std::fmt::Display| Error::new(ErrorCode::Internal, error.to_string());
    if wry::webview_version().is_err() {
        let message = "this PC has no WebView2 runtime";
        return Err(Error::not_found(message));
    }
    let mut events = EventLoopBuilder::with_user_event().build();
    let window = open_window(&events).map_err(|error| failed(&error))?;
    paint_text(&window, "프라나 엔진을 여는 중입니다");
    let is_drawn = Arc::new(AtomicBool::new(false));
    end_unless_drawn_in_time(is_drawn.clone());
    let mut context = WebContext::new(Some(launcher_data_folder()));
    let view = open_page(&window, &mut context, events.create_proxy());
    let view = view.map_err(|error| failed(&error))?;
    on_browser_failure(&view, || fail_to_open("process"));

    let mut page = Page {
        view,
        is_loaded: false,
        shown: String::new(),
    };
    events.run_return(|event, _, flow| match event {
        Event::NewEvents(StartCause::Init | StartCause::ResumeTimeReached { .. }) => {
            *flow = Flow::WaitUntil(Instant::now() + TICK);
            if program.tick(&window).is_break() {
                *flow = Flow::Exit;
            }
            page.show(&program.page());
        }
        Event::UserEvent(action) => {
            match action {
                PageAction::Minimize => window.set_minimized(true),
                PageAction::Close => *flow = Flow::Exit,
                PageAction::Loaded => {
                    page.is_loaded = true;
                    page.fit(window.inner_size(), window.scale_factor());
                }
                action => {
                    if action == PageAction::Drawn {
                        is_drawn.store(true, Ordering::Relaxed);
                    }
                    program.act(action, &window);
                }
            }
            page.show(&program.page());
        }
        Event::WindowEvent { event, .. } => match event {
            WindowEvent::CloseRequested => *flow = Flow::Exit,
            WindowEvent::Resized(size) => page.fit(size, window.scale_factor()),
            WindowEvent::ScaleFactorChanged {
                scale_factor,
                new_inner_size,
            } => page.fit(*new_inner_size, scale_factor),
            WindowEvent::Focused(true) => _ = page.view.focus(),
            _ => {}
        },
        _ => {}
    });
    Ok(())
}

fn open_window(events: &EventLoop<PageAction>) -> std::result::Result<Window, tao::error::OsError> {
    let mut builder = WindowBuilder::new()
        .with_title(TITLE)
        .with_window_classname(WINDOW_CLASS)
        .with_decorations(false)
        .with_undecorated_shadow(true)
        .with_resizable(false)
        .with_background_color((23, 24, 28, 255));
    if let Some(screen) = events.primary_monitor() {
        let (width, height): (f64, f64) = screen.size().into();
        // On a small screen the whole page shrinks, keeping its shape.
        let scale = screen
            .scale_factor()
            .min(width * 0.96 / PAGE_WIDTH)
            .min(height * 0.92 / PAGE_HEIGHT);
        let size = PhysicalSize::new(PAGE_WIDTH * scale, PAGE_HEIGHT * scale);
        let corner = screen.position();
        builder = builder
            .with_inner_size(size)
            .with_position(PhysicalPosition::new(
                f64::from(corner.x) + (width - size.width) / 2.0,
                f64::from(corner.y) + (height - size.height) / 2.0,
            ));
    }
    // Visible before WebView2 starts: in a window that is hidden then, its page stays invisible for good.
    let window = builder.build(events)?;
    round_corners(&window);
    window.set_focus();
    Ok(window)
}

fn open_page(
    window: &Window,
    context: &mut WebContext,
    events: EventLoopProxy<PageAction>,
) -> wry::Result<WebView> {
    let view = WebViewBuilder::new_with_web_context(context)
        .with_background_color((23, 24, 28, 255))
        .with_visible(false)
        // The page is one still picture with text: drawn by the CPU it looks the same on every PC, whatever its GPU
        // driver does.
        .with_additional_browser_args("--disable-gpu")
        .with_browser_accelerator_keys(false)
        .with_default_context_menus(false)
        .with_hotkeys_zoom(false)
        .with_devtools(false)
        .with_https_scheme(true)
        .with_custom_protocol("plana".to_owned(), |_, request| serve(request.uri().path()))
        .with_url("plana://launcher/index.html")
        .with_ipc_handler(move |message| match PageAction::parse(message.body()) {
            Ok(action) => _ = events.send_event(action),
            Err(error) => log::error!("{error}"),
        })
        .build(window)?;
    view.zoom(page_zoom(window.inner_size(), window.scale_factor()))?;
    Ok(view)
}

/// Shows all of the page, whatever the window's size and display scale are.
fn page_zoom(window: PhysicalSize<u32>, scale_factor: f64) -> f64 {
    f64::from(window.width) / (PAGE_WIDTH * scale_factor)
}

struct Page {
    view: WebView,
    is_loaded: bool,
    shown: String,
}

impl Page {
    fn show(&mut self, state: &Json) {
        let text = state.to_compact_text();
        if self.is_loaded && text != self.shown {
            _ = self.view.evaluate_script(&format!("receiveState({text})"));
            self.shown = text;
        }
    }

    fn fit(&self, window: PhysicalSize<u32>, scale_factor: f64) {
        // A hidden page stops its animations, and one that is not loaded would cover the painted text.
        let is_visible = self.is_loaded && window.width > 0;
        _ = self.view.set_visible(is_visible);
        if is_visible {
            _ = self.view.zoom(page_zoom(window, scale_factor));
        }
    }
}

fn serve(path: &str) -> Response<Cow<'static, [u8]>> {
    let name = path.trim_start_matches('/');
    let file = PageFiles::get(name).or_else(|| Fonts::get(name));
    let extension = Path::new(name).extension().unwrap_or_default();
    let content_type = match extension.to_str().unwrap_or_default() {
        "html" => "text/html; charset=utf-8",
        "css" => "text/css; charset=utf-8",
        "js" => "text/javascript; charset=utf-8",
        "webp" => "image/webp",
        _ => "font/woff2",
    };
    let mut answer = Response::new(Cow::default());
    match file {
        Some(file) => {
            let content_type = wry::http::HeaderValue::from_static(content_type);
            answer.headers_mut().insert("Content-Type", content_type);
            *answer.body_mut() = file.data;
        }
        None => *answer.status_mut() = wry::http::StatusCode::NOT_FOUND,
    }
    answer
}

fn offer_webview2() {
    let answer = rfd::MessageDialog::new()
        .set_title(TITLE)
        .set_description(
            "런처 화면에 필요한 Microsoft Edge WebView2가 이 PC에 없습니다.\n\
             확인을 누르면 Microsoft의 설치 파일을 받습니다. 설치한 뒤 다시 실행해 주세요.",
        )
        .set_buttons(rfd::MessageButtons::OkCancel)
        .show();
    if answer == rfd::MessageDialogResult::Ok {
        open_in_shell("https://go.microsoft.com/fwlink/p/?LinkId=2124703");
    }
}

/// On a thread of its own, because the window's may be the one that waits for WebView2 forever.
fn end_unless_drawn_in_time(is_drawn: Arc<AtomicBool>) {
    std::thread::spawn(move || {
        std::thread::sleep(PAGE_DEADLINE);
        if !is_drawn.load(Ordering::Relaxed) {
            fail_to_open("draw");
        }
    });
}

fn fail_to_open(step: &str) -> ! {
    show_error(&format!(
        "런처 화면을 열지 못했습니다. PC를 다시 시작한 뒤 실행해 주세요.\n\
         그래도 같으면 이 창을 찍어 보내 주세요. ({step})"
    ));
    std::process::exit(1);
}
