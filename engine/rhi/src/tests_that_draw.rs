use std::io::Write as _;
use std::path::PathBuf;
use std::sync::LazyLock;

use plana_core::error::Result;

use crate::device::has_graphics_card;
use crate::{check_graphics, find_shader_compiler};

/// For tests alone: `false` on a machine without a graphics driver that can run the engine or without the Slang
/// compiler, which is said once. On every other machine a renderer that does not start is a fault, so a test must not
/// skip itself for it.
pub fn can_tests_draw() -> bool {
    static CAN_DRAW: LazyLock<bool> = LazyLock::new(|| {
        let missing = missing_to_draw(find_shader_compiler(), check_graphics());
        if let Some(missing) = &missing {
            // Not by `println`, which cargo hides when the test passes. CI looks for lines that start with SKIP.
            let _ = writeln!(std::io::stderr(), "\nSKIP: no test draws: {missing}");
        }
        missing.is_none()
    });
    *CAN_DRAW
}

/// For tests alone: whether they draw on a graphics card. CI draws in software.
pub fn do_tests_draw_on_a_card() -> bool {
    static ON_A_CARD: LazyLock<bool> = LazyLock::new(has_graphics_card);
    *ON_A_CARD
}

fn missing_to_draw(shader_compiler: Option<PathBuf>, graphics: Result<()>) -> Option<String> {
    if shader_compiler.is_none() {
        return Some("the Slang compiler is not here".to_owned());
    }
    graphics.err().map(|error| error.to_string())
}

#[cfg(test)]
mod tests {
    use plana_core::error::{Error, ErrorCode};

    use super::missing_to_draw;

    #[test]
    fn a_test_draws_only_with_a_shader_compiler_and_a_graphics_driver() {
        let compiler = Some("slangc".into());
        assert_eq!(missing_to_draw(compiler.clone(), Ok(())), None);
        assert_eq!(
            missing_to_draw(None, Ok(())).as_deref(),
            Some("the Slang compiler is not here")
        );
        assert_eq!(
            missing_to_draw(
                compiler,
                Err(Error::new(ErrorCode::Unsupported, "no driver"))
            )
            .as_deref(),
            Some("no driver")
        );
    }
}
