mod drawing;
mod shaders;
mod window;

use std::path::Path;

use plana_rhi::{Gpu, GpuConfig, ShaderCompiler, find_shader_compiler};

/// The shaders of the engine, built into the cache of the tests.
fn shader_compiler() -> Option<ShaderCompiler> {
    let Some(program) = find_shader_compiler() else {
        println!("SKIP: the Slang compiler is not here");
        return None;
    };
    Some(ShaderCompiler {
        program,
        shader_folder: Path::new(env!("CARGO_MANIFEST_DIR")).join("../render/shaders"),
        cache_folder: Path::new(env!("CARGO_TARGET_TMPDIR")).join("shader_cache"),
    })
}

fn open_gpu() -> Option<Gpu> {
    let config = GpuConfig {
        validation: true,
        shaders: shader_compiler()?.into(),
        pipeline_cache_file: None,
    };
    match Gpu::open(config) {
        Ok(gpu) => Some(gpu),
        Err(error) => {
            println!("SKIP: {error}");
            None
        }
    }
}
