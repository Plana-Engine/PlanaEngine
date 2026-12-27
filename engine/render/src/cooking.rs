use std::path::Path;

use plana_core::error::Result;
use plana_rhi::{ShaderCompiler, ShaderName};

use crate::passes::surfaces::DEBUG_VIEWS;
use crate::surface_pipelines::surface_module;

/// Writes every shader of the engine and the surface code of a game, by its content path, as a packaged game reads
/// them. Returns how many there are.
pub fn cook_shaders(
    compiler: &ShaderCompiler,
    surface_code: &[(String, String)],
    folder: &Path,
) -> Result<usize> {
    let mut shaders = compiler.list_shaders()?;
    shaders.push(ShaderName {
        define: Some(DEBUG_VIEWS),
        ..ShaderName::from("PbrLit")
    });
    for (path, code) in surface_code {
        shaders.push(compiler.write_code(path, &surface_module(path, code))?);
    }
    compiler.cook(&shaders, folder)?;
    Ok(shaders.len())
}
