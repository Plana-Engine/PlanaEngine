use std::io::Write as _;
use std::sync::LazyLock;

use crate::{check_graphics, find_shader_compiler};

/// For tests alone: `false` on a machine without a graphics driver that can run the engine or without the Slang compiler, which is said once. On
/// every other machine a renderer that does not start is a fault, so a test must not skip itself for it.
pub fn can_tests_draw() -> bool {
    static CAN_DRAW: LazyLock<bool> = LazyLock::new(|| {
        let missing = match (find_shader_compiler(), check_graphics()) {
            (None, _) => "the Slang compiler is not here".to_owned(),
            (_, Err(error)) => error.to_string(),
            (Some(_), Ok(())) => return true,
        };
        // Not by `println`, which cargo hides when the test passes. CI looks for lines that start with SKIP.
        let _ = writeln!(std::io::stderr(), "\nSKIP: no test draws: {missing}");
        false
    });
    *CAN_DRAW
}
