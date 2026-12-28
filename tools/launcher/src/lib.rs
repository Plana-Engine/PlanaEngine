//! What the installer and the launcher share. The installer (`src/bin/plana_installer.rs`) brings the launcher and ends;
//! the launcher (`src/bin/plana_launcher.rs`) installs, updates, starts and removes the engine.

#[cfg(windows)]
pub mod desktop;
#[cfg(windows)]
pub mod graphics_check;
pub mod installation;
pub mod manifest;
pub mod my_games;
pub mod page;
pub mod session;
pub mod signature;
pub mod source;
#[cfg(windows)]
pub mod window;
