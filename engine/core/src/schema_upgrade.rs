use crate::bail;
use crate::error::{Error, ErrorCode, Result, ResultContext};
use crate::json::Json;

/// Changes a file of one `schema_version` to the next one.
pub type SchemaUpgradeStep = fn(&mut Json) -> Result<()>;

pub const fn current_schema_version(steps: &[SchemaUpgradeStep]) -> i32 {
    steps.len() as i32 + 1
}

/// Leaves the file as it is when a step fails.
pub fn upgrade_schema_version(root: &mut Json, steps: &[SchemaUpgradeStep]) -> Result<()> {
    if !root.is_object() {
        bail!("expected a JSON object");
    }
    let version = match &root["schema_version"] {
        version @ (Json::Integer(_) | Json::Unsigned(_)) => {
            version.as_i32().filter(|&version| version >= 1)
        }
        _ => None,
    };
    let Some(version) = version else {
        bail!("schema_version: expected a positive integer")
    };
    let current = current_schema_version(steps);
    if version > current {
        let message =
            format!("schema_version {version} is newer than this build reads ({current})");
        return Err(Error::new(ErrorCode::Unsupported, message));
    }
    if version == current {
        return Ok(());
    }
    let mut upgraded = root.clone();
    for (from, step) in (1..).zip(steps).skip(version as usize - 1) {
        step(&mut upgraded).context(format!("schema_version {from} -> {}", from + 1))?;
    }
    upgraded.set("schema_version", current);
    *root = upgraded;
    Ok(())
}
