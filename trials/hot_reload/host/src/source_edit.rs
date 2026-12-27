//! A change of a source file that is taken back when it goes out of scope.

use std::path::{Path, PathBuf};

pub struct SourceEdit {
    file: PathBuf,
    before: String,
}

impl SourceEdit {
    pub fn make(file: &str, old: &str, new: &str) -> Self {
        let file = Path::new(env!("CARGO_MANIFEST_DIR")).join("..").join(file);
        let before = std::fs::read_to_string(&file)
            .expect("a source file of the trial")
            .replace("\r\n", "\n");
        assert_eq!(
            before.matches(old).count(),
            1,
            "{old:?} in {}",
            file.display()
        );
        std::fs::write(&file, before.replace(old, new)).expect("a source file that can be written");
        Self { file, before }
    }
}

impl Drop for SourceEdit {
    fn drop(&mut self) {
        std::fs::write(&self.file, &self.before).expect("a source file that can be written");
    }
}
