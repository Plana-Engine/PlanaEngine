mod drawing;
mod shaders;
mod window;

use std::path::Path;

use plana_rhi::{Gpu, GpuConfig, ShaderCompiler, can_tests_draw, find_shader_compiler};

/// The shaders of the engine, built into the cache of the tests.
/// `None` on a machine that cannot draw.
fn shader_compiler() -> Option<ShaderCompiler> {
    can_tests_draw().then(|| ShaderCompiler {
        program: find_shader_compiler().unwrap(),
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
    Some(Gpu::open(config).unwrap())
}
