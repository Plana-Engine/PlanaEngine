use crate::NamedEnum;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum ParticlePlayback {
    #[default]
    Continuous,
    Once,
    Repeat,
}
