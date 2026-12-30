//! Shows finished pictures in a window.

use std::sync::Arc;

use plana_core::error::{Error, ErrorCode, Result};
use wgpu::rwh::{HasDisplayHandle, HasWindowHandle};
use wgpu::{CurrentSurfaceTexture, PresentMode, TextureFormat};

use crate::Gpu;

pub trait Window: HasWindowHandle + HasDisplayHandle + Send + Sync + 'static {}
impl<T: HasWindowHandle + HasDisplayHandle + Send + Sync + 'static> Window for T {}

/// When a finished picture appears.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum VSync {
    /// With the next refresh of the screen, so the frame rate stays at or below it.
    #[default]
    On,
    /// As soon as it is ready.
    Off,
}

/// The pictures of one window.
pub struct WindowSurface {
    instance: wgpu::Instance,
    window: Arc<dyn Window>,
    surface: wgpu::Surface<'static>,
    format: TextureFormat,
    present_mode: PresentMode,
    /// What the pictures were last made with, unless they have to be made anew.
    size: Option<(u32, u32)>,
    /// It was told that the window has no pictures now.
    is_refused: bool,
}

/// Goes to the window with `show`.
pub struct WindowPicture {
    pub view: wgpu::TextureView,
    picture: wgpu::SurfaceTexture,
}

pub(crate) fn make_surface(
    instance: &wgpu::Instance,
    window: &Arc<dyn Window>,
) -> Result<wgpu::Surface<'static>> {
    instance
        .create_surface(Arc::clone(window))
        .map_err(|error| {
            let message = format!("Vulkan cannot draw into the window: {error}");
            Error::new(ErrorCode::DeviceLost, message)
        })
}

/// One with 8 bits and without conversion, since the last pass writes sRGB values itself.
fn choose_format(formats: &[TextureFormat]) -> Option<TextureFormat> {
    let plain = [TextureFormat::Bgra8Unorm, TextureFormat::Rgba8Unorm];
    let is_plain = |format: &&TextureFormat| plain.contains(format);
    formats.iter().find(is_plain).or(formats.first()).copied()
}

fn choose_present_mode(vsync: VSync, modes: &[PresentMode]) -> PresentMode {
    let free = [PresentMode::Mailbox, PresentMode::Immediate];
    match vsync {
        VSync::On => PresentMode::Fifo,
        VSync::Off => free
            .into_iter()
            .find(|mode| modes.contains(mode))
            .unwrap_or(PresentMode::Fifo),
    }
}

impl WindowSurface {
    pub(crate) fn new(
        instance: wgpu::Instance,
        adapter: &wgpu::Adapter,
        window: Arc<dyn Window>,
        surface: wgpu::Surface<'static>,
        vsync: VSync,
    ) -> Result<Self> {
        let abilities = surface.get_capabilities(adapter);
        let format = choose_format(&abilities.formats).ok_or_else(|| {
            let message = "the window has no color format that the graphics card can write";
            Error::new(ErrorCode::Unsupported, message)
        })?;
        Ok(Self {
            instance,
            window,
            surface,
            format,
            present_mode: choose_present_mode(vsync, &abilities.present_modes),
            size: None,
            is_refused: false,
        })
    }

    pub fn format(&self) -> TextureFormat {
        self.format
    }

    /// Whether its pictures have this size. Else the next one makes them anew, for which a driver may need the thread of
    /// the window: that thread must not wait for another that draws meanwhile.
    pub fn fits(&self, size: (u32, u32)) -> bool {
        self.size == Some(size)
    }

    /// Returns whether the window took it. Drivers refuse while a window is changing its size.
    fn fit(&mut self, gpu: &Gpu, size: (u32, u32)) -> bool {
        let refusals = gpu.device.push_error_scope(wgpu::ErrorFilter::Validation);
        self.surface.configure(
            &gpu.device,
            &wgpu::SurfaceConfiguration {
                usage: wgpu::TextureUsages::RENDER_ATTACHMENT,
                format: self.format,
                color_space: wgpu::SurfaceColorSpace::Auto,
                width: size.0,
                height: size.1,
                present_mode: self.present_mode,
                desired_maximum_frame_latency: Gpu::FRAMES_IN_FLIGHT as u32,
                alpha_mode: wgpu::CompositeAlphaMode::Auto,
                view_formats: Vec::new(),
            },
        );
        let refusal = pollster::block_on(refusals.pop());
        self.size = refusal.is_none().then_some(size);
        let was_refused = std::mem::replace(&mut self.is_refused, refusal.is_some());
        if let Some(refusal) = refusal.filter(|_| !was_refused) {
            log::warn!(
                "The window takes no pictures now, which every frame tries again: {refusal}"
            );
        }
        !self.is_refused
    }

    /// The picture to draw into now, in the size of the window. `None` when the window shows nothing, such as while it
    /// is minimized, covered or has just changed; the next frame tries again. With `VSync::On` this waits for the screen.
    pub fn next_picture(&mut self, gpu: &Gpu, size: (u32, u32)) -> Result<Option<WindowPicture>> {
        if size.0 == 0 || size.1 == 0 {
            return Ok(None);
        }
        if !self.fits(size) {
            let fits = self.fit(gpu, size);
            gpu.check()?;
            if !fits {
                return Ok(None);
            }
        }
        match self.surface.get_current_texture() {
            CurrentSurfaceTexture::Success(picture) => return Ok(Some(picture_of(picture))),
            CurrentSurfaceTexture::Suboptimal(picture) => {
                self.size = None;
                return Ok(Some(picture_of(picture)));
            }
            CurrentSurfaceTexture::Outdated => self.size = None,
            CurrentSurfaceTexture::Lost => {
                gpu.check()?;
                self.surface = make_surface(&self.instance, &self.window)?;
                self.size = None;
            }
            CurrentSurfaceTexture::Timeout | CurrentSurfaceTexture::Occluded => {}
            CurrentSurfaceTexture::Validation => {
                self.size = None;
                gpu.check()?;
            }
        }
        Ok(None)
    }
}

fn picture_of(picture: wgpu::SurfaceTexture) -> WindowPicture {
    WindowPicture {
        view: picture
            .texture
            .create_view(&wgpu::TextureViewDescriptor::default()),
        picture,
    }
}

impl WindowPicture {
    /// After the commands that draw it were handed to the queue.
    pub fn show(self, gpu: &Gpu) {
        gpu.queue.present(self.picture);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn colors_go_to_the_screen_without_a_second_conversion() {
        let offered = [TextureFormat::Bgra8UnormSrgb, TextureFormat::Rgba8Unorm];
        assert_eq!(choose_format(&offered), Some(TextureFormat::Rgba8Unorm));
        assert_eq!(choose_format(&offered[..1]), Some(offered[0]));
        assert_eq!(choose_format(&[]), None);
    }

    #[test]
    fn without_vsync_the_mode_that_does_not_tear_comes_first() {
        let all = [
            PresentMode::Fifo,
            PresentMode::Immediate,
            PresentMode::Mailbox,
        ];
        assert_eq!(choose_present_mode(VSync::On, &all), PresentMode::Fifo);
        assert_eq!(choose_present_mode(VSync::Off, &all), PresentMode::Mailbox);
        let immediate = choose_present_mode(VSync::Off, &all[..2]);
        assert_eq!(immediate, PresentMode::Immediate);
        let fifo = choose_present_mode(VSync::Off, &all[..1]);
        assert_eq!(fifo, PresentMode::Fifo);
    }
}
