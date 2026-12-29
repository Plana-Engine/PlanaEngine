use std::fmt;

use crate::reflect::NamedEnum;

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
pub enum ErrorCode {
    NotFound,
    InvalidData,
    Unsupported,
    IoFailed,
    Refused,
    /// The user or the program stopped it.
    Cancelled,
    /// The window or the graphics device cannot be used.
    DeviceLost,
    Internal,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Error {
    pub code: ErrorCode,
    pub message: String,
}

pub type Result<T> = std::result::Result<T, Error>;

impl Error {
    pub fn new(code: ErrorCode, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
        }
    }

    pub fn invalid(message: impl Into<String>) -> Self {
        Self::new(ErrorCode::InvalidData, message)
    }

    pub fn not_found(message: impl Into<String>) -> Self {
        Self::new(ErrorCode::NotFound, message)
    }

    pub fn refused(message: impl Into<String>) -> Self {
        Self::new(ErrorCode::Refused, message)
    }

    #[must_use]
    pub fn context(mut self, context: impl fmt::Display) -> Self {
        self.message.insert_str(0, &format!("{context}: "));
        self
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for Error {}

pub trait ResultContext<T> {
    fn context(self, context: impl fmt::Display) -> Result<T>;
}

impl<T> ResultContext<T> for Result<T> {
    fn context(self, context: impl fmt::Display) -> Result<T> {
        self.map_err(|error| error.context(context))
    }
}

/// Returns an `InvalidData` failure from the function.
#[macro_export]
macro_rules! bail {
    ($($text:tt)*) => {
        return Err($crate::error::Error::invalid(format!($($text)*)))
    };
}
