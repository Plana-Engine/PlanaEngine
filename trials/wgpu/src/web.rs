//! The browser program: one canvas, `Kind::Portable`, numbers handed to the page.
use crate::gpu::{Kind, Mode, Renderer};
use crate::scene::{Rays, Scene, camera};
use std::cell::{Cell, RefCell};
use std::rc::Rc;
use wasm_bindgen::prelude::*;

#[wasm_bindgen]
pub struct Trial {
    renderer: Renderer,
    scene: Scene,
    surface: wgpu::Surface<'static>,
    config: wgpu::SurfaceConfiguration,
    gpu_ms: Rc<Cell<f64>>,
    reading: Rc<Cell<bool>>,
    error: Rc<RefCell<String>>,
    about: String,
}

#[wasm_bindgen]
impl Trial {
    pub async fn create(
        canvas: web_sys::HtmlCanvasElement,
        bytes: Vec<u8>,
        bricks: usize,
        direct: bool,
    ) -> Result<Trial, JsValue> {
        console_error_panic_hook::set_once();
        let text = |e: &dyn std::fmt::Display| JsValue::from_str(&e.to_string());
        let mut description = wgpu::InstanceDescriptor::new_without_display_handle();
        description.backends = wgpu::Backends::BROWSER_WEBGPU;
        let instance = wgpu::Instance::new(description);
        let size = (canvas.width(), canvas.height());
        let surface = instance.create_surface(wgpu::SurfaceTarget::Canvas(canvas)).map_err(|e| text(&e))?;
        let adapter = instance
            .request_adapter(&wgpu::RequestAdapterOptions {
                power_preference: wgpu::PowerPreference::HighPerformance,
                compatible_surface: Some(&surface),
                ..Default::default()
            })
            .await
            .map_err(|e| text(&e))?;
        let features =
            adapter.features() & (wgpu::Features::TIMESTAMP_QUERY | wgpu::Features::INDIRECT_FIRST_INSTANCE);
        let (device, queue) = adapter
            .request_device(&wgpu::DeviceDescriptor {
                required_features: features,
                required_limits: wgpu::Limits::default(),
                ..Default::default()
            })
            .await
            .map_err(|e| text(&e))?;
        let error = Rc::new(RefCell::new(String::new()));
        let scene = Scene::read(&bytes, bricks);
        let format = surface.get_capabilities(&adapter).formats[0].remove_srgb_suffix();
        let mut config = surface.get_default_config(&adapter, size.0, size.1).ok_or("no surface format")?;
        config.format = format;
        surface.configure(&device, &config);
        let scope = device.push_error_scope(wgpu::ErrorFilter::Validation);
        let mode = if direct { Mode::Direct } else { Mode::Indirect };
        let renderer = Renderer::new(device, queue, Kind::Portable, mode, Rays::Off, &scene, size, format, Default::default());
        if let Some(e) = scope.pop().await {
            *error.borrow_mut() = e.to_string();
        }
        let about = format!("{:?}, {features:?}", adapter.get_info());
        Ok(Trial {
            renderer,
            scene,
            surface,
            config,
            gpu_ms: Rc::new(Cell::new(f64::NAN)),
            reading: Rc::new(Cell::new(false)),
            error,
            about,
        })
    }

    pub fn about(&self) -> String {
        self.about.clone()
    }
    pub fn error(&self) -> String {
        self.error.borrow().clone()
    }
    pub fn instances(&self) -> usize {
        self.scene.instances.len()
    }
    pub fn draws_on_gpu(&self) -> bool {
        self.renderer.can_draw_indirect
    }
    /// The GPU time of the last frame that was read back, in milliseconds; NaN where the browser has no timer.
    pub fn gpu_ms(&self) -> f64 {
        self.gpu_ms.get()
    }

    /// Draws one frame; `turn` and `rise` (radians) come from dragging.
    pub fn draw(&mut self, at: f32, turn: f32, rise: f32, width: u32, height: u32) {
        if (width, height) != (self.config.width, self.config.height) {
            (self.config.width, self.config.height) = (width, height);
            self.surface.configure(&self.renderer.device, &self.config);
            self.renderer.resize((width, height));
        }
        let (wgpu::CurrentSurfaceTexture::Success(texture) | wgpu::CurrentSurfaceTexture::Suboptimal(texture)) =
            self.surface.get_current_texture()
        else {
            return;
        };
        let (eye, target) = camera(at);
        let ahead = glam::Quat::from_rotation_y(turn) * (target - eye);
        let ahead = glam::Quat::from_axis_angle(ahead.cross(glam::Vec3::Y).normalize(), rise) * ahead;
        let frame = self.scene.frame(eye, eye + ahead, width, height);
        self.renderer.times_wanted = !self.reading.get();
        let (_, times) = self.renderer.render(&frame, &texture.texture.create_view(&Default::default()));
        self.renderer.queue.present(texture);
        if let Some(buffer) = times {
            self.reading.set(true);
            let (reading, gpu_ms, from) = (self.reading.clone(), self.gpu_ms.clone(), buffer.clone());
            buffer.slice(..).map_async(wgpu::MapMode::Read, move |result| {
                if result.is_ok() {
                    let bytes = from.slice(..).get_mapped_range().unwrap().to_vec();
                    let ticks: Vec<u64> = bytes.chunks(8).map(|c| u64::from_le_bytes(c.try_into().unwrap())).collect();
                    gpu_ms.set(ticks[1].saturating_sub(ticks[0]) as f64 / 1e6);
                    from.unmap();
                }
                reading.set(false);
            });
        }
    }
}
