//! The graphics device: opens it, builds the Slang shaders and names what they read. Passes use `wgpu` itself for the
//! rest.

mod device;
mod pipelines;
mod readback;
mod rays;
mod reflection;
mod shaders;
mod vulkan;

pub use device::{Gpu, GpuConfig, RayTracing, StorageBuffer, TargetTexture};
pub use pipelines::{
    BindResource, ComputePipeline, GroupLayout, Pipeline, RenderPipeline, RenderRecipe, ShaderEntry,
};
pub use readback::Readback;
pub use rays::{
    MeshBuffers, RayInstance, RayMesh, RayMeshBuild, RayMeshMotion, RayScene, RayTriangles,
};
pub use shaders::{ShaderCompiler, ShaderName, find_shader_compiler};
pub use wgpu;
