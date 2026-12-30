//! The graphics device: opens it, builds the Slang shaders and names what they read. Passes use `wgpu` itself for the
//! rest.

mod bind_groups;
mod device;
mod gpu_timer;
mod memory;
mod pass_marks;
mod pipeline_cache;
mod pipelines;
mod rays;
mod readback;
mod reflection;
pub mod renderdoc;
mod shaders;
mod surface;
mod tests_that_draw;
mod vulkan;

pub use device::{Gpu, GpuConfig, RayTracing, StorageBuffer, TargetTexture, check_graphics};
pub use gpu_timer::{GpuTimer, GpuTimes, PassTime};
pub use memory::{GpuMemory, MemoryPart};
pub use pass_marks::FrameEncoder;
pub use pipelines::{
    BindResource, ComputePipeline, GroupLayout, OWN_GROUP, Pipeline, RenderPipeline, RenderRecipe,
    ShaderEntry,
};
pub use rays::{MeshBuffers, RayInstance, RayMesh, RayMeshMotion, RayScene, RayTriangles};
pub use readback::Readback;
pub use shaders::{ReadShaderFile, ShaderCompiler, ShaderName, ShaderSource, find_shader_compiler};
pub use surface::{VSync, Window, WindowPicture, WindowSurface};
pub use tests_that_draw::{can_tests_draw, do_tests_draw_on_a_card};
pub use wgpu;
