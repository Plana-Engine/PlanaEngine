//! Converts FBX files to GLB.

use std::path::Path;

use crate::error::{Error, Result};

pub fn convert_to_glb(_file: &Path) -> Result<Vec<u8>> {
    Err(Error::invalid("not ported yet"))
}
