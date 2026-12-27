use crate::NamedEnum;

/// The volume setting that a sound follows.
#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum SoundCategory {
    Effects,
    Music,
    Ambience,
    Ui,
}
