//! Reads the known keys of a JSON object and reports the first wrong or unknown one.
//!
//! ```
//! use plana_core::json::Json;
//! use plana_core::reader::read_object;
//!
//! let file = Json::parse(br#"{"Clip": "walk"}"#)?;
//! let (clip, weight) = read_object(&file, "blend", |blend| {
//!     Ok((blend.required::<String>("Clip")?, blend.get_or("Weight", 1.0_f32)?))
//! })?;
//! assert_eq!((clip.as_str(), weight), ("walk", 1.0));
//! # Ok::<(), plana_core::error::Error>(())
//! ```

use std::cell::RefCell;

use crate::asset_path::{AssetPath, PathKind, check_form};
use crate::error::{Error, Result};
use crate::json::Json;
use crate::math::{Vec2, Vec3, Vec4};
use crate::names::describe_unknown_name;
use crate::reflect::NamedEnum;
use crate::string_id::StringId;

pub struct JsonObjectReader<'a> {
    object: &'a Json,
    path: String,
    allow_unknown: bool,
    read_keys: RefCell<Vec<String>>,
    error: Option<String>,
}

pub trait FromJson: Sized {
    /// The error says what the value must be, without the key.
    fn from_json(value: &Json) -> std::result::Result<Self, String>;
}

macro_rules! from_json {
    ($($type:ty, $expected:literal, $convert:expr;)*) => {
        $(impl FromJson for $type {
            fn from_json(value: &Json) -> std::result::Result<Self, String> {
                #[allow(clippy::redundant_closure_call)]
                ($convert)(value).ok_or_else(|| concat!("must be ", $expected).to_owned())
            }
        })*
    };
}

fn floats<const COUNT: usize>(value: &Json) -> Option<[f32; COUNT]> {
    vector::<f32>(value)?.try_into().ok()
}

fn vector<T: FromJson>(value: &Json) -> Option<Vec<T>> {
    match value {
        Json::Array(elements) => elements
            .iter()
            .map(|element| T::from_json(element).ok())
            .collect(),
        _ => None,
    }
}

from_json! {
    bool, "true or false", Json::as_bool;
    f32, "a finite number", Json::as_f32;
    f64, "a finite number", Json::as_f64;
    i32, "an integer from -2147483648 to 2147483647", Json::as_i32;
    i64, "an integer", Json::as_i64;
    u32, "an integer from 0 to 4294967295", Json::as_u32;
    u64, "a non-negative integer", Json::as_u64;
    String, "a string", |v: &Json| v.as_str().map(str::to_owned);
    StringId, "a string", |v: &Json| v.as_str().map(StringId::new);
    Vec<String>, "an array of strings", vector;
    Vec<f32>, "an array of finite numbers", vector;
    Vec<i32>, "an array of integers from -2147483648 to 2147483647", vector;
    Vec<u32>, "an array of integers from 0 to 4294967295", vector;
    Vec2, "an array of 2 finite numbers", |v| floats::<2>(v).map(Vec2::from);
    Vec3, "an array of 3 finite numbers", |v| floats::<3>(v).map(Vec3::from);
    Vec4, "an array of 4 finite numbers", |v| floats::<4>(v).map(Vec4::from);
}

impl<T: NamedEnum> FromJson for T {
    fn from_json(value: &Json) -> std::result::Result<Self, String> {
        let name = value.as_str().ok_or("must be a string")?;
        let known: Vec<_> = T::ALL.iter().map(|(name, _)| *name).collect();
        T::from_name(name).ok_or_else(|| describe_unknown_name("value", name, &known))
    }
}

impl<K: PathKind> FromJson for AssetPath<K> {
    fn from_json(value: &Json) -> std::result::Result<Self, String> {
        let path = value.as_str().ok_or("must be a string")?;
        check_form::<K>(path).map_err(|error| error.message)?;
        Ok(Self::from_text(path))
    }
}
impl<K: PathKind> FromJson for Vec<AssetPath<K>> {
    fn from_json(value: &Json) -> std::result::Result<Self, String> {
        let Json::Array(elements) = value else {
            return Err("must be an array".to_owned());
        };
        elements.iter().map(FromJson::from_json).collect()
    }
}

/// Gives `read` the object, then refuses a key that it did not ask for. `path` names the object in errors.
pub fn read_object<'a, T>(
    object: &'a Json,
    path: impl Into<String>,
    read: impl FnOnce(&JsonObjectReader<'a>) -> Result<T>,
) -> Result<T> {
    JsonObjectReader::new(object, path).read_with(read)
}

/// The same for a file of others, whose unknown keys are left alone.
pub fn read_object_allowing_unknown<'a, T>(
    object: &'a Json,
    path: impl Into<String>,
    read: impl FnOnce(&JsonObjectReader<'a>) -> Result<T>,
) -> Result<T> {
    JsonObjectReader::allowing_unknown(object, path).read_with(read)
}

impl<'a> JsonObjectReader<'a> {
    fn read_with<T>(mut self, read: impl FnOnce(&Self) -> Result<T>) -> Result<T> {
        if let Some(error) = self.error.take() {
            return Err(Error::invalid(error));
        }
        let value = read(&self)?;
        self.finish()?;
        Ok(value)
    }

    /// The failure of a key whose value is of the right type and still wrong.
    pub fn error(&self, key: &str, message: impl std::fmt::Display) -> Error {
        Error::invalid(format!("{}: {message}", self.child_path(key)))
    }

    /// `None` when the key is missing.
    pub fn get<T: FromJson>(&self, key: &str) -> Result<Option<T>> {
        let value = self.find(key).map(T::from_json).transpose();
        value.map_err(|error| self.error(key, error))
    }

    pub fn get_or<T: FromJson>(&self, key: &str, default: T) -> Result<T> {
        Ok(self.get(key)?.unwrap_or(default))
    }

    pub fn get_or_default<T: FromJson + Default>(&self, key: &str) -> Result<T> {
        Ok(self.get(key)?.unwrap_or_default())
    }

    /// `None` when the key is missing or null.
    pub fn get_nullable<T: FromJson>(&self, key: &str) -> Result<Option<T>> {
        if self.find(key).is_some_and(Json::is_null) {
            return Ok(None);
        }
        self.get(key)
    }

    pub fn required<T: FromJson>(&self, key: &str) -> Result<T> {
        self.get(key)?.ok_or_else(|| self.error(key, "is required"))
    }

    /// `None` when the key is missing.
    pub fn object<T>(
        &self,
        key: &str,
        read: impl FnOnce(&JsonObjectReader<'a>) -> Result<T>,
    ) -> Result<Option<T>> {
        match self.find(key) {
            None => Ok(None),
            Some(value) if value.is_object() => self
                .child(value, self.child_path(key))
                .read_with(read)
                .map(Some),
            Some(_) => Err(self.error(key, "must be an object")),
        }
    }

    /// What `read` makes of each object in the array; nothing when the key is missing.
    pub fn array<T>(
        &self,
        key: &str,
        mut read: impl FnMut(&JsonObjectReader<'a>) -> Result<T>,
    ) -> Result<Vec<T>> {
        match self.find(key) {
            None => Ok(Vec::new()),
            Some(Json::Array(elements)) => elements
                .iter()
                .enumerate()
                .map(|(index, element)| {
                    self.child(element, self.element_path(key, index))
                        .read_with(&mut read)
                })
                .collect(),
            Some(_) => Err(self.error(key, "must be an array")),
        }
    }

    pub fn new(object: &'a Json, path: impl Into<String>) -> Self {
        let path = path.into();
        let error = (!object.is_object()).then(|| {
            format!(
                "{} must be an object",
                if path.is_empty() { "the file" } else { &path }
            )
        });
        Self {
            object,
            path,
            allow_unknown: false,
            read_keys: RefCell::new(Vec::new()),
            error,
        }
    }

    pub fn allowing_unknown(object: &'a Json, path: impl Into<String>) -> Self {
        Self {
            allow_unknown: true,
            ..Self::new(object, path)
        }
    }

    pub fn find(&self, key: &str) -> Option<&'a Json> {
        self.skip(key);
        self.object.find(key)
    }

    /// Accepts a key that is read somewhere else.
    pub fn skip(&self, key: &str) {
        let mut read_keys = self.read_keys.borrow_mut();
        if !read_keys.iter().any(|known| known == key) {
            read_keys.push(key.to_owned());
        }
    }

    pub fn has(&self, key: &str) -> bool {
        self.object.contains(key)
    }

    pub fn keys(&self) -> impl Iterator<Item = &'a String> + use<'a> {
        self.object.members().keys()
    }

    pub fn fail(&mut self, key: &str, message: impl std::fmt::Display) {
        if self.error.is_none() {
            self.error = Some(format!("{}: {message}", self.child_path(key)));
        }
    }

    pub fn has_error(&self) -> bool {
        self.error.is_some()
    }

    pub fn child_path(&self, key: &str) -> String {
        if self.path.is_empty() {
            key.to_owned()
        } else {
            format!("{}.{key}", self.path)
        }
    }

    pub fn element_path(&self, key: &str, index: usize) -> String {
        format!("{}[{index}]", self.child_path(key))
    }

    /// Leaves `out` as it is when the key is missing or wrong.
    pub fn read<T: FromJson>(&mut self, key: &str, out: &mut T) {
        if let Some(value) = self.find(key) {
            match T::from_json(value) {
                Ok(parsed) => *out = parsed,
                Err(error) => self.fail(key, error),
            }
        }
    }

    pub fn read_required<T: FromJson>(&mut self, key: &str, out: &mut T) {
        if !self.has(key) {
            self.fail(key, "is required");
        }
        self.read(key, out);
    }

    /// Nothing when the key is missing or null.
    pub fn read_optional<T: FromJson>(&mut self, key: &str) -> Option<T> {
        let value = self.find(key)?;
        if value.is_null() {
            return None;
        }
        T::from_json(value)
            .map_err(|error| self.fail(key, error))
            .ok()
    }

    pub fn read_object(&mut self, key: &str, parse: impl FnOnce(&mut JsonObjectReader<'a>)) {
        match self.find(key) {
            None => {}
            Some(value) if value.is_object() => {
                let mut child = self.child(value, self.child_path(key));
                parse(&mut child);
                self.absorb(child);
            }
            Some(_) => self.fail(key, "must be an object"),
        }
    }

    pub fn read_array(&mut self, key: &str, mut parse: impl FnMut(&mut JsonObjectReader<'a>)) {
        match self.find(key) {
            None => {}
            Some(Json::Array(elements)) => {
                for (index, element) in elements.iter().enumerate() {
                    let mut child = self.child(element, self.element_path(key, index));
                    parse(&mut child);
                    self.absorb(child);
                    if self.has_error() {
                        return;
                    }
                }
            }
            Some(_) => self.fail(key, "must be an array"),
        }
    }

    fn child(&self, value: &'a Json, path: String) -> JsonObjectReader<'a> {
        if self.allow_unknown {
            Self::allowing_unknown(value, path)
        } else {
            Self::new(value, path)
        }
    }

    fn absorb(&mut self, child: JsonObjectReader<'a>) {
        if let Err(error) = child.finish() {
            self.error.get_or_insert(error.message);
        }
    }

    pub fn finish(self) -> Result<()> {
        if let Some(error) = self.error {
            return Err(Error::invalid(error));
        }
        if self.allow_unknown {
            return Ok(());
        }
        let read_keys = self.read_keys.into_inner();
        match self
            .object
            .members()
            .keys()
            .find(|key| !read_keys.contains(key))
        {
            None => Ok(()),
            Some(key) => Err(Error::invalid(format!(
                "{}: {}",
                self.path,
                describe_unknown_name("key", key, &read_keys)
            ))),
        }
    }
}
