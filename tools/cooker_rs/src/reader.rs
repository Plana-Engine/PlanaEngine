//! Reads the known keys of a JSON object and reports the first wrong or unknown one.

use std::cell::RefCell;

use crate::error::{Error, Result};
use crate::json::Json;
use crate::math::{Vec2, Vec3, Vec4};

pub struct JsonObjectReader<'a> {
    object: &'a Json,
    path: String,
    allow_unknown: bool,
    read_keys: RefCell<Vec<String>>,
    error: Option<String>,
}

pub trait FromJson: Sized {
    const EXPECTED: &'static str;
    fn from_json(value: &Json) -> Option<Self>;
}

macro_rules! from_json {
    ($($type:ty, $expected:literal, $convert:expr;)*) => {
        $(impl FromJson for $type {
            const EXPECTED: &'static str = $expected;
            fn from_json(value: &Json) -> Option<Self> {
                #[allow(clippy::redundant_closure_call)]
                ($convert)(value)
            }
        })*
    };
}

fn floats<const COUNT: usize>(value: &Json) -> Option<[f32; COUNT]> {
    vector::<f32>(value)?.try_into().ok()
}

fn vector<T: FromJson>(value: &Json) -> Option<Vec<T>> {
    match value {
        Json::Array(elements) => elements.iter().map(T::from_json).collect(),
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
    Vec<String>, "an array of strings", vector;
    Vec<f32>, "an array of finite numbers", vector;
    Vec<i32>, "an array of integers from -2147483648 to 2147483647", vector;
    Vec<u32>, "an array of integers from 0 to 4294967295", vector;
    Vec2, "an array of 2 finite numbers", |v| floats::<2>(v).map(Vec2::from);
    Vec3, "an array of 3 finite numbers", |v| floats::<3>(v).map(Vec3::from);
    Vec4, "an array of 4 finite numbers", |v| floats::<4>(v).map(Vec4::from);
}

impl<'a> JsonObjectReader<'a> {
    pub fn new(object: &'a Json, path: impl Into<String>) -> Self {
        let path = path.into();
        let error = (!object.is_object())
            .then(|| format!("{} must be an object", if path.is_empty() { "the file" } else { &path }));
        Self { object, path, allow_unknown: false, read_keys: RefCell::new(Vec::new()), error }
    }

    pub fn allowing_unknown(object: &'a Json, path: impl Into<String>) -> Self {
        Self { allow_unknown: true, ..Self::new(object, path) }
    }

    pub fn find(&self, key: &str) -> Option<&'a Json> {
        self.skip(key);
        self.object.find(key)
    }

    /// Accepts a key that is read somewhere else.
    pub fn skip(&self, key: &str) {
        self.read_keys.borrow_mut().push(key.to_owned());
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
        if self.path.is_empty() { key.to_owned() } else { format!("{}.{key}", self.path) }
    }

    pub fn element_path(&self, key: &str, index: usize) -> String {
        format!("{}[{index}]", self.child_path(key))
    }

    /// Leaves `out` as it is when the key is missing or wrong.
    pub fn read<T: FromJson>(&mut self, key: &str, out: &mut T) {
        if let Some(value) = self.find(key) {
            match T::from_json(value) {
                Some(parsed) => *out = parsed,
                None => self.fail(key, format_args!("must be {}", T::EXPECTED)),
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
        let parsed = T::from_json(value);
        if parsed.is_none() {
            self.fail(key, format_args!("must be {}", T::EXPECTED));
        }
        parsed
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
        if self.allow_unknown { Self::allowing_unknown(value, path) } else { Self::new(value, path) }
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
        match self.object.members().keys().find(|key| !read_keys.contains(key)) {
            None => Ok(()),
            Some(key) => {
                Err(Error::invalid(format!("{}: {}", self.path, describe_unknown_name("key", key, &read_keys))))
            }
        }
    }
}

/// "unknown key 'wieght' (known: clip, weight)"; from a long list it also names the closest one.
pub fn describe_unknown_name(what: &str, name: &str, known: &[impl AsRef<str>]) -> String {
    const EASY_TO_SCAN: usize = 12;
    let list = known.iter().map(AsRef::as_ref).collect::<Vec<_>>().join(", ");
    let mut hint = String::new();
    if known.len() > EASY_TO_SCAN {
        let wanted = name.to_ascii_lowercase();
        let distance = |known: &str| {
            let candidate = known.to_ascii_lowercase();
            if candidate.contains(&wanted) || wanted.contains(&candidate) {
                1
            } else {
                edit_distance(wanted.as_bytes(), candidate.as_bytes())
            }
        };
        if let Some(closest) = known.iter().map(AsRef::as_ref).min_by_key(|known| distance(known)) {
            if distance(closest) * 2 <= name.len() {
                hint = format!("; did you mean '{closest}'?");
            }
        }
    }
    format!("unknown {what} '{name}' (known: {}){hint}", if list.is_empty() { "none" } else { &list })
}

fn edit_distance(left: &[u8], right: &[u8]) -> usize {
    let mut row: Vec<usize> = (0..=right.len()).collect();
    for (left_index, left_byte) in left.iter().enumerate() {
        let mut diagonal = row[0];
        row[0] = left_index + 1;
        for (right_index, right_byte) in right.iter().enumerate() {
            let replaced = diagonal + usize::from(left_byte != right_byte);
            diagonal = row[right_index + 1];
            row[right_index + 1] = replaced.min(diagonal + 1).min(row[right_index] + 1);
        }
    }
    row[right.len()]
}
