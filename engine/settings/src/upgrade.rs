use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::schema_upgrade::SchemaUpgradeStep;

pub(super) const UPGRADE_STEPS: &[SchemaUpgradeStep] = &[let_headphones_be_automatic];

/// They were only on or off.
fn let_headphones_be_automatic(root: &mut Json) -> Result<()> {
    let sound = root.get_mut("sound");
    let Some(headphones) = sound.and_then(|sound| sound.get_mut("headphones")) else {
        return Ok(());
    };
    let Some(is_on) = headphones.as_bool() else {
        bail!("sound.headphones: must be true or false");
    };
    *headphones = if is_on { "On" } else { "Off" }.into();
    Ok(())
}
