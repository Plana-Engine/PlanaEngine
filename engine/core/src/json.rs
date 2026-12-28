//! The engine's JSON value: numbers keep whether they were written as integers, keys are sorted.

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::ops::{Index, IndexMut};

use crate::error::{Error, Result};

#[derive(Clone, Debug, Default)]
pub enum Json {
    #[default]
    Null,
    Bool(bool),
    Integer(i64),
    Unsigned(u64),
    Number(f64),
    String(String),
    Array(Vec<Json>),
    Object(BTreeMap<String, Json>),
}

static NULL: Json = Json::Null;
static NO_MEMBERS: BTreeMap<String, Json> = BTreeMap::new();

macro_rules! json_from {
    ($($from:ty => $make:expr),* $(,)?) => {
        $(impl From<$from> for Json {
            fn from(value: $from) -> Self {
                #[allow(clippy::redundant_closure_call)]
                ($make)(value)
            }
        })*
    };
}
json_from! {
    bool => Json::Bool,
    i32 => |v| Json::Integer(i64::from(v)),
    i64 => Json::Integer,
    u8 => |v| Json::Unsigned(u64::from(v)),
    u16 => |v| Json::Unsigned(u64::from(v)),
    u32 => |v| Json::Unsigned(u64::from(v)),
    u64 => Json::Unsigned,
    usize => |v| Json::Unsigned(v as u64),
    f64 => Json::Number,
    f32 => |v| Json::Number(widen_by_decimal(v)),
    &str => |v: &str| Json::String(v.to_owned()),
    &String => |v: &String| Json::String(v.clone()),
    String => Json::String,
}

/// `None` becomes null.
impl<T> From<Option<T>> for Json
where
    Json: From<T>,
{
    fn from(value: Option<T>) -> Self {
        value.map_or(Json::Null, Json::from)
    }
}

impl<T: Into<Json>> From<Vec<T>> for Json {
    fn from(values: Vec<T>) -> Self {
        Json::Array(values.into_iter().map(Into::into).collect())
    }
}

impl<T: Into<Json> + Clone> From<&[T]> for Json {
    fn from(values: &[T]) -> Self {
        Json::Array(values.iter().cloned().map(Into::into).collect())
    }
}

/// An object from `"key": value` pairs.
#[macro_export]
macro_rules! json_object {
    ($($key:literal : $value:expr),* $(,)?) => {{
        #[allow(unused_mut)]
        let mut members = std::collections::BTreeMap::new();
        $(members.insert(String::from($key), $crate::json::Json::from($value));)*
        $crate::json::Json::Object(members)
    }};
}

/// An f32 is held as the number its shortest text names (0.01 instead of 0.00999999977). A large
/// whole number keeps all its digits unless the scientific form is shorter.
fn widen_by_decimal(number: f32) -> f64 {
    let plain = f64::from(number);
    if !number.is_finite() {
        return plain;
    }
    if number.fract() == 0.0 && format!("{plain}").len() <= format!("{number:e}").len() + 2 {
        return plain;
    }
    match format!("{number}").parse::<f64>() {
        Ok(widened) if widened.abs() <= f64::from(f32::MAX) && widened as f32 == number => widened,
        _ => plain,
    }
}

impl Json {
    pub fn array() -> Self {
        Json::Array(Vec::new())
    }
    pub fn object() -> Self {
        Json::Object(BTreeMap::new())
    }

    pub fn is_null(&self) -> bool {
        matches!(self, Json::Null)
    }
    pub fn is_object(&self) -> bool {
        matches!(self, Json::Object(_))
    }
    pub fn is_array(&self) -> bool {
        matches!(self, Json::Array(_))
    }
    pub fn is_string(&self) -> bool {
        matches!(self, Json::String(_))
    }
    pub fn is_number(&self) -> bool {
        matches!(self, Json::Integer(_) | Json::Unsigned(_) | Json::Number(_))
    }

    pub fn as_bool(&self) -> Option<bool> {
        match self {
            Json::Bool(value) => Some(*value),
            _ => None,
        }
    }
    pub fn as_f64(&self) -> Option<f64> {
        match self {
            Json::Number(value) => value.is_finite().then_some(*value),
            Json::Integer(value) => Some(*value as f64),
            Json::Unsigned(value) => Some(*value as f64),
            _ => None,
        }
    }
    pub fn as_f32(&self) -> Option<f32> {
        self.as_f64()
            .filter(|value| value.abs() <= f64::from(f32::MAX))
            .map(|value| value as f32)
    }
    pub fn as_i64(&self) -> Option<i64> {
        match self {
            Json::Integer(value) => Some(*value),
            Json::Unsigned(value) => i64::try_from(*value).ok(),
            _ => None,
        }
    }
    pub fn as_i32(&self) -> Option<i32> {
        self.as_i64().and_then(|value| i32::try_from(value).ok())
    }
    pub fn as_u64(&self) -> Option<u64> {
        match self {
            Json::Unsigned(value) => Some(*value),
            Json::Integer(value) => u64::try_from(*value).ok(),
            _ => None,
        }
    }
    pub fn as_u32(&self) -> Option<u32> {
        self.as_u64().and_then(|value| u32::try_from(value).ok())
    }
    pub fn as_usize(&self) -> Option<usize> {
        self.as_u64().and_then(|value| usize::try_from(value).ok())
    }
    pub fn as_str(&self) -> Option<&str> {
        match self {
            Json::String(text) => Some(text),
            _ => None,
        }
    }

    pub fn get(&self, key: &str) -> Option<&Json> {
        self.members().get(key)
    }
    pub fn contains(&self, key: &str) -> bool {
        self.get(key).is_some()
    }
    pub fn elements(&self) -> &[Json] {
        match self {
            Json::Array(elements) => elements,
            _ => &[],
        }
    }
    pub fn members(&self) -> &BTreeMap<String, Json> {
        match self {
            Json::Object(members) => members,
            _ => &NO_MEMBERS,
        }
    }
    pub fn str_or<'a>(&'a self, key: &str, default: &'a str) -> &'a str {
        self[key].as_str().unwrap_or(default)
    }
    pub fn is_empty(&self) -> bool {
        match self {
            Json::Null => true,
            Json::String(text) => text.is_empty(),
            Json::Array(elements) => elements.is_empty(),
            Json::Object(members) => members.is_empty(),
            _ => false,
        }
    }

    /// The members to write to; a null becomes an object.
    ///
    /// # Panics
    /// When the value is neither an object nor null.
    pub fn members_mut(&mut self) -> &mut BTreeMap<String, Json> {
        if self.is_null() {
            *self = Json::object();
        }
        match self {
            Json::Object(members) => members,
            _ => panic!("writing a key into a JSON value that is not an object"),
        }
    }
    pub fn get_mut(&mut self, key: &str) -> Option<&mut Json> {
        match self {
            Json::Object(members) => members.get_mut(key),
            _ => None,
        }
    }
    /// The object under the key; makes an empty one when there is none.
    pub fn entry_object(&mut self, key: &str) -> &mut Json {
        let entry = &mut self[key];
        if !entry.is_object() {
            *entry = Json::object();
        }
        entry
    }
    pub fn set(&mut self, key: &str, value: impl Into<Json>) {
        self.members_mut().insert(key.to_owned(), value.into());
    }
    pub fn remove(&mut self, key: &str) {
        if let Json::Object(members) = self {
            members.remove(key);
        }
    }
    /// Puts the values of `patch` over these, object by object.
    pub fn merge(&mut self, patch: &Json) {
        for (key, value) in patch.members() {
            if value.is_object() {
                self.entry_object(key).merge(value);
            } else {
                self.set(key, value.clone());
            }
        }
    }
    /// # Panics
    /// When the value is neither an array nor null.
    pub fn push(&mut self, element: impl Into<Json>) {
        if self.is_null() {
            *self = Json::array();
        }
        match self {
            Json::Array(elements) => elements.push(element.into()),
            _ => panic!("pushing onto a JSON value that is not an array"),
        }
    }

    pub fn parse(text: &[u8]) -> Result<Json> {
        let mut parser = Parser { text, at: 0 };
        if text.starts_with(b"\xEF\xBB\xBF") {
            parser.at = 3;
        }
        let value = parser.document();
        value.map_err(|(at, what)| {
            let before = &text[..at.min(text.len())];
            let line = before.iter().filter(|&&c| c == b'\n').count() + 1;
            let line_begin = before
                .iter()
                .rposition(|&c| c == b'\n')
                .map_or(0, |i| i + 1);
            Error::invalid(format!(
                "parse error at line {line}, column {}: {what}",
                before.len() - line_begin + 1
            ))
        })
    }

    pub fn to_canonical_text(&self) -> String {
        let mut out = String::new();
        self.write_canonical(0, &mut out);
        out.push('\n');
        out
    }

    pub fn to_compact_text(&self) -> String {
        let mut out = String::new();
        self.write_compact(&mut out);
        out
    }

    /// Where a number is that no file can hold, such as "Transform.Position[1]".
    pub fn find_not_finite(&self) -> Option<String> {
        let joined = |place: String, inner: String| match inner.chars().next() {
            None | Some('[') => place + &inner,
            Some(_) => format!("{place}.{inner}"),
        };
        match self {
            Json::Number(value) if !value.is_finite() => Some(String::new()),
            Json::Array(elements) => elements.iter().enumerate().find_map(|(index, element)| {
                Some(joined(format!("[{index}]"), element.find_not_finite()?))
            }),
            Json::Object(members) => members
                .iter()
                .find_map(|(key, member)| Some(joined(key.clone(), member.find_not_finite()?))),
            _ => None,
        }
    }

    fn is_scalar(&self) -> bool {
        !self.is_object() && !self.is_array()
    }

    fn fits_on_one_line(&self) -> bool {
        self.is_scalar()
            || self.is_empty()
            || (self.is_array() && self.elements().iter().all(Json::is_scalar))
    }

    fn write_scalar(&self, canonical: bool, out: &mut String) {
        match self {
            Json::Null | Json::Array(_) | Json::Object(_) => out.push_str("null"),
            Json::Bool(value) => out.push_str(if *value { "true" } else { "false" }),
            Json::Integer(value) => _ = write!(out, "{value}"),
            Json::Unsigned(value) => _ = write!(out, "{value}"),
            Json::Number(value) if !value.is_finite() => out.push_str("null"),
            Json::Number(value) => write_number(*value, canonical, out),
            Json::String(text) => write_quoted(text, out),
        }
    }

    fn write_compact(&self, out: &mut String) {
        match self {
            Json::Array(elements) => {
                out.push('[');
                for (index, element) in elements.iter().enumerate() {
                    if index > 0 {
                        out.push(',');
                    }
                    element.write_compact(out);
                }
                out.push(']');
            }
            Json::Object(members) => {
                out.push('{');
                for (index, (key, member)) in members.iter().enumerate() {
                    if index > 0 {
                        out.push(',');
                    }
                    write_quoted(key, out);
                    out.push(':');
                    member.write_compact(out);
                }
                out.push('}');
            }
            _ => self.write_scalar(false, out),
        }
    }

    fn write_canonical(&self, indent: usize, out: &mut String) {
        if self.is_scalar() {
            self.write_scalar(true, out);
        } else if self.is_empty() {
            out.push_str(if self.is_object() { "{}" } else { "[]" });
        } else if self.is_array() && self.fits_on_one_line() {
            out.push('[');
            for (index, element) in self.elements().iter().enumerate() {
                if index > 0 {
                    out.push_str(", ");
                }
                element.write_scalar(true, out);
            }
            out.push(']');
        } else if self.is_array() {
            out.push_str("[\n");
            let count = self.elements().len();
            for (index, element) in self.elements().iter().enumerate() {
                push_spaces(indent + 2, out);
                element.write_canonical(indent + 2, out);
                out.push_str(if index + 1 < count { ",\n" } else { "\n" });
            }
            push_spaces(indent, out);
            out.push(']');
        } else {
            let mut entries: Vec<_> = self.members().iter().collect();
            entries.sort_by_key(|(key, value)| (lead_rank(key), !value.fits_on_one_line()));
            out.push_str("{\n");
            for (index, (key, value)) in entries.iter().enumerate() {
                push_spaces(indent + 2, out);
                write_quoted(key, out);
                out.push_str(": ");
                value.write_canonical(indent + 2, out);
                out.push_str(if index + 1 < entries.len() {
                    ",\n"
                } else {
                    "\n"
                });
            }
            push_spaces(indent, out);
            out.push('}');
        }
    }
}

/// The member, or null when there is none.
impl<K: AsRef<str> + ?Sized> Index<&K> for Json {
    type Output = Json;

    fn index(&self, key: &K) -> &Json {
        self.get(key.as_ref()).unwrap_or(&NULL)
    }
}

/// The member to write to; a null becomes an object, and a missing member null.
impl<K: AsRef<str> + ?Sized> IndexMut<&K> for Json {
    /// # Panics
    /// When the value is neither an object nor null.
    fn index_mut(&mut self, key: &K) -> &mut Json {
        let members = self.members_mut();
        members.entry(key.as_ref().to_owned()).or_default()
    }
}

/// The element, or null when there is none.
impl Index<usize> for Json {
    type Output = Json;

    fn index(&self, index: usize) -> &Json {
        self.elements().get(index).unwrap_or(&NULL)
    }
}

impl IndexMut<usize> for Json {
    /// # Panics
    /// When there is no such element.
    fn index_mut(&mut self, index: usize) -> &mut Json {
        match self {
            Json::Array(elements) => &mut elements[index],
            _ => panic!("writing an element of a JSON value that is not an array"),
        }
    }
}

impl PartialEq for Json {
    fn eq(&self, other: &Json) -> bool {
        match (self, other) {
            (Json::Null, Json::Null) => true,
            (Json::Bool(a), Json::Bool(b)) => a == b,
            (Json::String(a), Json::String(b)) => a == b,
            (Json::Array(a), Json::Array(b)) => a == b,
            (Json::Object(a), Json::Object(b)) => a == b,
            (Json::Number(_), b) if b.is_number() => {
                self.as_f64().is_some() && self.as_f64() == b.as_f64()
            }
            (a, Json::Number(_)) if a.is_number() => other == self,
            (a, b) if a.is_number() && b.is_number() => {
                if a.as_i64().is_some() {
                    a.as_i64() == b.as_i64()
                } else {
                    a.as_u64() == b.as_u64()
                }
            }
            _ => false,
        }
    }
}

fn push_spaces(count: usize, out: &mut String) {
    out.extend(std::iter::repeat_n(' ', count));
}

fn lead_rank(key: &str) -> usize {
    const LEAD_KEYS: [&str; 5] = ["SchemaVersion", "Name", "Type", "Do", "Tool"];
    LEAD_KEYS
        .iter()
        .position(|lead| *lead == key)
        .unwrap_or(LEAD_KEYS.len())
}

/// Shortest text that reads back as the same number, always with a decimal point.
fn write_number(value: f64, canonical: bool, out: &mut String) {
    if value == 0.0 {
        out.push_str(if !canonical && value.is_sign_negative() {
            "-0.0"
        } else {
            "0.0"
        });
        return;
    }
    let magnitude = value.abs();
    // The compact form is nlohmann::json's, which goes to exponents at other sizes and pads them to two digits.
    let fixed = if canonical {
        (1e-5..1e16).contains(&magnitude)
    } else {
        (1e-4..1e15).contains(&magnitude)
    };
    if fixed {
        let text = format!("{value}");
        out.push_str(&text);
        if !text.contains('.') {
            out.push_str(".0");
        }
        return;
    }
    let text = format!("{value:e}");
    let (digits, exponent) = text.split_once('e').unwrap_or((&text, "0"));
    out.push_str(digits);
    if canonical {
        if !digits.contains('.') {
            out.push_str(".0");
        }
        _ = write!(out, "e{exponent}");
        return;
    }
    let (sign, size) = exponent
        .strip_prefix('-')
        .map_or(('+', exponent), |size| ('-', size));
    _ = write!(out, "e{sign}{size:0>2}");
}

fn write_quoted(text: &str, out: &mut String) {
    out.push('"');
    for character in text.chars() {
        match character {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\u{8}' => out.push_str("\\b"),
            '\u{c}' => out.push_str("\\f"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            c if c < ' ' => _ = write!(out, "\\u{:04x}", u32::from(c)),
            c => out.push(c),
        }
    }
    out.push('"');
}

type ParseResult<T> = std::result::Result<T, (usize, &'static str)>;

/// Text nested deeper is refused, because comparing, writing or dropping the value would use up the thread's stack.
const DEEPEST_LEVEL: usize = 256;

/// Reads standard JSON and skips `//` and `/* */` comments.
struct Parser<'a> {
    text: &'a [u8],
    at: usize,
}

enum Open {
    Array(Vec<Json>),
    Object(BTreeMap<String, Json>, String),
}

impl Parser<'_> {
    fn document(&mut self) -> ParseResult<Json> {
        let mut open: Vec<Open> = Vec::new();
        loop {
            self.skip_blank()?;
            if open.len() == DEEPEST_LEVEL && matches!(self.peek(), Some(b'[' | b'{')) {
                return Err((
                    self.at,
                    "arrays and objects are nested more than 256 levels deep",
                ));
            }
            let mut value = match self.peek() {
                Some(b'[') => {
                    self.at += 1;
                    self.skip_blank()?;
                    if self.peek() == Some(b']') {
                        self.at += 1;
                        Json::array()
                    } else {
                        open.push(Open::Array(Vec::new()));
                        continue;
                    }
                }
                Some(b'{') => {
                    self.at += 1;
                    self.skip_blank()?;
                    if self.peek() == Some(b'}') {
                        self.at += 1;
                        Json::object()
                    } else {
                        let key = self.key()?;
                        open.push(Open::Object(BTreeMap::new(), key));
                        continue;
                    }
                }
                _ => self.scalar()?,
            };
            // Puts the value into its container, and closes every container that ends with it.
            loop {
                self.skip_blank()?;
                let next = self.peek();
                match open.last_mut() {
                    None if next.is_some() => {
                        return Err((self.at, "text after the end of the document"));
                    }
                    None => return Ok(value),
                    Some(Open::Array(elements)) => {
                        elements.push(value);
                        match next {
                            Some(b',') => {
                                self.at += 1;
                                break;
                            }
                            Some(b']') => {
                                self.at += 1;
                                value = Json::Array(std::mem::take(elements));
                            }
                            _ => return Err((self.at, "expected ',' or ']'")),
                        }
                    }
                    Some(Open::Object(members, key)) => {
                        members.insert(std::mem::take(key), value);
                        match next {
                            Some(b',') => {
                                self.at += 1;
                                self.skip_blank()?;
                                let key_begin = self.at;
                                *key = self.key()?;
                                if members.contains_key(key) {
                                    return Err((
                                        key_begin,
                                        "the object already has a member with this key",
                                    ));
                                }
                                break;
                            }
                            Some(b'}') => {
                                self.at += 1;
                                value = Json::Object(std::mem::take(members));
                            }
                            _ => return Err((self.at, "expected ',' or '}'")),
                        }
                    }
                }
                open.pop();
            }
        }
    }

    fn peek(&self) -> Option<u8> {
        self.text.get(self.at).copied()
    }

    fn skip_blank(&mut self) -> ParseResult<()> {
        loop {
            match self.peek() {
                Some(b' ' | b'\t' | b'\r' | b'\n') => self.at += 1,
                Some(b'/') => {
                    let rest = &self.text[self.at..];
                    if rest.starts_with(b"//") {
                        self.at += rest.iter().position(|&c| c == b'\n').unwrap_or(rest.len());
                    } else if rest.starts_with(b"/*") {
                        let end = rest[2..].windows(2).position(|pair| pair == b"*/");
                        self.at += end.ok_or((self.at, "a comment does not end"))? + 4;
                    } else {
                        return Err((self.at, "expected a comment"));
                    }
                }
                _ => return Ok(()),
            }
        }
    }

    fn key(&mut self) -> ParseResult<String> {
        if self.peek() != Some(b'"') {
            return Err((self.at, "expected a key in quotes"));
        }
        let key = self.string()?;
        self.skip_blank()?;
        if self.peek() != Some(b':') {
            return Err((self.at, "expected ':'"));
        }
        self.at += 1;
        Ok(key)
    }

    fn scalar(&mut self) -> ParseResult<Json> {
        match self.peek() {
            Some(b'"') => Ok(Json::String(self.string()?)),
            Some(b'-' | b'0'..=b'9') => self.number(),
            _ => {
                let words = [
                    ("true", Json::Bool(true)),
                    ("false", Json::Bool(false)),
                    ("null", Json::Null),
                ];
                for (word, value) in words {
                    if self.text[self.at..].starts_with(word.as_bytes()) {
                        self.at += word.len();
                        return Ok(value);
                    }
                }
                Err((self.at, "expected a value"))
            }
        }
    }

    fn digits(&mut self) -> ParseResult<()> {
        let begin = self.at;
        while matches!(self.peek(), Some(b'0'..=b'9')) {
            self.at += 1;
        }
        if self.at == begin {
            Err((self.at, "expected a digit"))
        } else {
            Ok(())
        }
    }

    fn number(&mut self) -> ParseResult<Json> {
        let begin = self.at;
        let negative = self.peek() == Some(b'-');
        if negative {
            self.at += 1;
        }
        if self.peek() == Some(b'0') {
            self.at += 1;
        } else {
            self.digits()?;
        }
        let mut whole = true;
        if self.peek() == Some(b'.') {
            whole = false;
            self.at += 1;
            self.digits()?;
        }
        if matches!(self.peek(), Some(b'e' | b'E')) {
            whole = false;
            self.at += 1;
            if matches!(self.peek(), Some(b'+' | b'-')) {
                self.at += 1;
            }
            self.digits()?;
        }
        let text = std::str::from_utf8(&self.text[begin..self.at])
            .expect("a number is digits, signs, a dot and an e");
        if whole && negative {
            if let Ok(value) = text.parse() {
                return Ok(Json::Integer(value));
            }
        } else if whole && let Ok(value) = text.parse() {
            return Ok(Json::Unsigned(value));
        }
        match text.parse::<f64>() {
            Ok(value) if value.is_finite() => Ok(Json::Number(value)),
            _ => Err((begin, "the number is out of range")),
        }
    }

    fn hex4(&mut self) -> ParseResult<u32> {
        let digits = self
            .text
            .get(self.at..self.at + 4)
            .ok_or((self.at, "expected 4 hex digits"))?;
        let mut value = 0;
        for &digit in digits {
            value = value * 16
                + char::from(digit)
                    .to_digit(16)
                    .ok_or((self.at, "expected 4 hex digits"))?;
        }
        self.at += 4;
        Ok(value)
    }

    fn string(&mut self) -> ParseResult<String> {
        let begin = self.at;
        self.at += 1;
        let mut out = Vec::new();
        loop {
            let character = self.peek().ok_or((begin, "a string does not end"))?;
            self.at += 1;
            match character {
                b'"' => break,
                0..=0x1F => return Err((self.at - 1, "a control character in a string")),
                b'\\' => {
                    let escape = self.peek().ok_or((begin, "a string does not end"))?;
                    self.at += 1;
                    match escape {
                        b'"' | b'\\' | b'/' => out.push(escape),
                        b'b' => out.push(8),
                        b'f' => out.push(12),
                        b'n' => out.push(b'\n'),
                        b'r' => out.push(b'\r'),
                        b't' => out.push(b'\t'),
                        b'u' => {
                            let mut code = self.hex4()?;
                            if (0xD800..0xDC00).contains(&code) {
                                if !self.text[self.at..].starts_with(b"\\u") {
                                    return Err((self.at, "half of a surrogate pair"));
                                }
                                self.at += 2;
                                let low = self.hex4()?;
                                if !(0xDC00..0xE000).contains(&low) {
                                    return Err((self.at, "half of a surrogate pair"));
                                }
                                code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                            }
                            let character = char::from_u32(code)
                                .ok_or((self.at, "half of a surrogate pair"))?;
                            out.extend_from_slice(character.encode_utf8(&mut [0; 4]).as_bytes());
                        }
                        _ => return Err((self.at - 1, "an unknown escape")),
                    }
                }
                _ => out.push(character),
            }
        }
        String::from_utf8(out)
            .ok()
            .ok_or((begin, "a string is not UTF-8"))
    }
}
