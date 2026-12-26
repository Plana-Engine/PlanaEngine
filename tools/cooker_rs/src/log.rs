//! Prints like the engine's logger and keeps the warnings for the JSON report.

use std::sync::{Mutex, PoisonError};

static WARNINGS: Mutex<Vec<String>> = Mutex::new(Vec::new());

pub fn warn(message: String) {
    eprintln!("[WARN][Cooker] {message}");
    WARNINGS.lock().unwrap_or_else(PoisonError::into_inner).push(message);
}

pub fn info(message: &str) {
    eprintln!("[INFO][Cooker] {message}");
}

pub fn warnings() -> Vec<String> {
    WARNINGS.lock().unwrap_or_else(PoisonError::into_inner).clone()
}
