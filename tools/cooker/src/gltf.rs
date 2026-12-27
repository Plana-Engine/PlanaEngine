//! Reads .gltf and .glb files as fastgltf 1.0.1 does with the cooker's options: the same defaults, and the same files
//! refused with the same words.

use std::path::{Path, PathBuf};

use crate::format::AlphaMode;
use plana_core::bail;
use plana_core::bytes::read_pod;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{Mat4, max};
use plana_platform::disk::read_file;

const INVALID_GLTF: &str = "The glTF is either missing something or has invalid data.";
const INVALID_JSON: &str = "An error occurred while parsing the JSON.";
const INVALID_GLB: &str = "The GLB container is invalid.";
const INVALID_URI: &str = "A URI from a buffer or image failed to be parsed.";
const INVALID_VERSION: &str = "The glTF version string is invalid or not recognized.";
const UNSUPPORTED_VERSION: &str = "The glTF version is not supported by fastgltf.";
const MISSING_FIELD: &str = "A field is missing that is required by the glTF spec.";
const MISSING_FILE: &str = "An external file (a buffer or image) was not found.";
const NOT_ENABLED_EXTENSION: &str =
    "One or more extensions are required by the glTF but not enabled in the Parser.";
const UNKNOWN_EXTENSION: &str = "An extension required by the glTF is not supported by fastgltf.";
const INVALID_FILE: &str = "The file data is invalid, or the file type could not be determined.";
const OUT_OF_RANGE: &str =
    "A numeric value in the JSON is outside of the range fastgltf can represent.";

const READ_EXTENSIONS: [&str; 7] = [
    "KHR_materials_unlit",
    "KHR_mesh_quantization",
    "KHR_materials_emissive_strength",
    "KHR_texture_transform",
    "KHR_materials_ior",
    "KHR_materials_specular",
    "KHR_materials_clearcoat",
];

fn refuse<T>(why: &str) -> Result<T> {
    Err(Error::invalid(format!(
        "fastgltf Parser::loadGltf failed: {why}"
    )))
}

fn invalid<T>() -> Result<T> {
    refuse(INVALID_GLTF)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Component {
    I8,
    U8,
    I16,
    U16,
    I32,
    U32,
    F32,
    F16,
    I64,
    U64,
    /// Not a component type that glTF knows.
    Invalid,
}

impl Component {
    fn from_code(code: u64) -> Self {
        match code {
            5120 => Self::I8,
            5121 => Self::U8,
            5122 => Self::I16,
            5123 => Self::U16,
            5124 => Self::I32,
            5125 => Self::U32,
            5126 => Self::F32,
            5131 => Self::F16,
            5134 => Self::I64,
            5135 => Self::U64,
            _ => Self::Invalid,
        }
    }

    fn size(self) -> usize {
        match self {
            Self::I8 | Self::U8 => 1,
            Self::I16 | Self::U16 | Self::F16 => 2,
            Self::I32 | Self::U32 | Self::F32 => 4,
            Self::I64 | Self::U64 => 8,
            Self::Invalid => 0,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Shape {
    Scalar,
    Vec2,
    Vec3,
    Vec4,
    Mat2,
    Mat3,
    Mat4,
}

impl Shape {
    fn from_name(name: &str) -> Option<Self> {
        Some(match name {
            "SCALAR" => Self::Scalar,
            "VEC2" => Self::Vec2,
            "VEC3" => Self::Vec3,
            "VEC4" => Self::Vec4,
            "MAT2" => Self::Mat2,
            "MAT3" => Self::Mat3,
            "MAT4" => Self::Mat4,
            _ => return None,
        })
    }

    fn of_count(count: usize) -> Self {
        match count {
            1 => Self::Scalar,
            2 => Self::Vec2,
            3 => Self::Vec3,
            4 => Self::Vec4,
            16 => Self::Mat4,
            _ => panic!("no element has {count} components"),
        }
    }

    fn component_count(self) -> usize {
        match self {
            Self::Scalar => 1,
            Self::Vec2 => 2,
            Self::Vec3 => 3,
            Self::Vec4 | Self::Mat2 => 4,
            Self::Mat3 => 9,
            Self::Mat4 => 16,
        }
    }

    fn element_size(self, component: Component) -> usize {
        let columns = match self {
            Self::Mat2 => 2,
            Self::Mat3 => 3,
            Self::Mat4 => 4,
            _ => return self.component_count() * component.size(),
        };
        // The columns of a matrix begin at multiples of four bytes.
        columns * (columns * component.size()).next_multiple_of(4)
    }
}

#[derive(Clone, Debug)]
pub struct Sparse {
    count: usize,
    indices_view: usize,
    indices_offset: usize,
    index_component: Component,
    values_view: usize,
    values_offset: usize,
}

#[derive(Clone, Debug)]
pub struct Accessor {
    pub component: Component,
    pub shape: Shape,
    pub count: usize,
    view: Option<usize>,
    byte_offset: usize,
    normalized: bool,
    sparse: Option<Sparse>,
}

#[derive(Clone, Debug)]
struct BufferView {
    buffer: usize,
    byte_offset: usize,
    byte_length: usize,
    byte_stride: Option<usize>,
}

pub enum ImageSource {
    Bytes(Vec<u8>),
    View(usize),
    /// A URI that is no local file.
    Foreign,
}

#[derive(Clone, Copy, Debug)]
pub struct TextureInfo {
    pub texture: usize,
    pub uv_set: usize,
    pub has_transform: bool,
    /// The normal scale or the occlusion strength.
    pub amount: f32,
}

pub struct GltfMaterial {
    pub name: String,
    pub base_color: [f32; 4],
    pub metallic: f32,
    pub roughness: f32,
    pub base_color_texture: Option<TextureInfo>,
    pub metallic_roughness_texture: Option<TextureInfo>,
    pub normal_texture: Option<TextureInfo>,
    pub occlusion_texture: Option<TextureInfo>,
    pub emissive_texture: Option<TextureInfo>,
    pub emissive: [f32; 3],
    pub emissive_strength: f32,
    pub alpha_mode: AlphaMode,
    pub alpha_cutoff: f32,
    pub double_sided: bool,
    pub unlit: bool,
    pub ior: f32,
    /// Factor and color.
    pub specular: Option<(f32, [f32; 3])>,
    /// Factor and roughness.
    pub clearcoat: Option<[f32; 2]>,
}

#[derive(Clone, Debug)]
pub struct Attributes(Vec<(String, usize)>);

impl Attributes {
    pub fn accessor(&self, name: &str) -> Option<usize> {
        self.0
            .iter()
            .find(|(attribute, _)| attribute == name)
            .map(|&(_, accessor)| accessor)
    }
    pub fn has(&self, name: &str) -> bool {
        self.accessor(name).is_some()
    }
}

pub struct Primitive {
    pub attributes: Attributes,
    pub targets: Vec<Attributes>,
    pub is_triangles: bool,
    pub indices: Option<usize>,
    pub material: Option<usize>,
}

pub struct Mesh {
    pub primitives: Vec<Primitive>,
}

#[derive(Clone, Copy, Debug)]
pub struct Transform {
    pub translation: [f32; 3],
    pub rotation_xyzw: [f32; 4],
    pub scale: [f32; 3],
}

pub struct Node {
    pub name: String,
    pub mesh: Option<usize>,
    pub skin: Option<usize>,
    pub children: Vec<usize>,
    pub transform: Transform,
}

pub struct Skin {
    pub joints: Vec<usize>,
    pub inverse_bind_matrices: Option<usize>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Path3d {
    Translation,
    Rotation,
    Scale,
    Weights,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum KeyInterpolation {
    Linear,
    Step,
    CubicSpline,
}

pub struct AnimationChannel {
    pub sampler: usize,
    pub node: Option<usize>,
    pub path: Path3d,
}

pub struct AnimationSampler {
    pub input: usize,
    pub output: usize,
    pub interpolation: KeyInterpolation,
}

pub struct GltfAnimation {
    pub name: String,
    pub channels: Vec<AnimationChannel>,
    pub samplers: Vec<AnimationSampler>,
}

pub struct Gltf {
    pub accessors: Vec<Accessor>,
    buffer_views: Vec<BufferView>,
    buffers: Vec<Vec<u8>>,
    pub images: Vec<ImageSource>,
    /// The image of each texture; none when only an extension gives it.
    pub textures: Vec<Option<usize>>,
    pub materials: Vec<GltfMaterial>,
    pub meshes: Vec<Mesh>,
    pub nodes: Vec<Node>,
    pub skins: Vec<Skin>,
    pub animations: Vec<GltfAnimation>,
    pub scenes: Vec<Vec<usize>>,
    pub default_scene: Option<usize>,
}

/// What the components of an element are read as.
pub trait Number: Copy + Default {
    fn from_f32(value: f32) -> Self;
    fn from_i64(value: i64, normalized_max: Option<i64>) -> Self;
    fn from_u64(value: u64, normalized_max: Option<u64>) -> Self;
}

impl Number for f32 {
    fn from_f32(value: f32) -> Self {
        value
    }
    fn from_i64(value: i64, normalized_max: Option<i64>) -> Self {
        normalized_max.map_or(value as f32, |largest| {
            max(value as f32 / largest as f32, -1.0)
        })
    }
    fn from_u64(value: u64, normalized_max: Option<u64>) -> Self {
        normalized_max.map_or(value as f32, |largest| {
            max(value as f32 / largest as f32, -1.0)
        })
    }
}

impl Number for u32 {
    fn from_f32(value: f32) -> Self {
        value as u32
    }
    fn from_i64(value: i64, _: Option<i64>) -> Self {
        value as u32
    }
    fn from_u64(value: u64, _: Option<u64>) -> Self {
        value as u32
    }
}

fn half_to_f32(bits: u16) -> f32 {
    let sign = if bits & 0x8000 == 0 { 1.0 } else { -1.0 };
    let exponent = i32::from((bits >> 10) & 0x1F);
    let fraction = f32::from(bits & 0x3FF) / 1024.0;
    match exponent {
        0 => sign * fraction * 2f32.powi(-14),
        31 if fraction == 0.0 => sign * f32::INFINITY,
        31 => f32::NAN,
        _ => sign * (1.0 + fraction) * 2f32.powi(exponent - 15),
    }
}

fn read_component<N: Number>(
    component: Component,
    bytes: &[u8],
    index: usize,
    normalized: bool,
) -> N {
    macro_rules! at {
        ($scalar:ty) => {{
            const SIZE: usize = size_of::<$scalar>();
            let mut raw = [0; SIZE];
            raw.copy_from_slice(&bytes[index * SIZE..(index + 1) * SIZE]);
            <$scalar>::from_le_bytes(raw)
        }};
    }
    macro_rules! signed {
        ($scalar:ty) => {
            N::from_i64(
                i64::from(at!($scalar)),
                normalized.then(|| i64::from(<$scalar>::MAX)),
            )
        };
    }
    macro_rules! unsigned {
        ($scalar:ty) => {
            N::from_u64(
                u64::from(at!($scalar)),
                normalized.then(|| u64::from(<$scalar>::MAX)),
            )
        };
    }
    match component {
        Component::I8 => signed!(i8),
        Component::U8 => unsigned!(u8),
        Component::I16 => signed!(i16),
        Component::U16 => unsigned!(u16),
        Component::I32 => signed!(i32),
        Component::U32 => unsigned!(u32),
        Component::I64 => signed!(i64),
        Component::U64 => unsigned!(u64),
        Component::F16 => N::from_f32(half_to_f32(at!(u16))),
        Component::F32 => N::from_f32(at!(f32)),
        Component::Invalid => N::default(),
    }
}

fn read_element<N: Number, const COUNT: usize>(
    component: Component,
    bytes: &[u8],
    normalized: bool,
) -> [N; COUNT] {
    std::array::from_fn(|index| read_component(component, bytes, index, normalized))
}

impl Gltf {
    /// Elements of `element_size` bytes lie `stride` bytes apart, the first one `offset` bytes into the view.
    fn check_elements_fit(
        &self,
        view: usize,
        offset: usize,
        count: usize,
        [element_size, stride]: [usize; 2],
    ) -> Result<()> {
        let bytes = self.find_view_bytes(view)?.len();
        if count == 0 {
            return Ok(());
        }
        let after_first = bytes
            .checked_sub(offset)
            .and_then(|rest| rest.checked_sub(element_size));
        if after_first.is_none_or(|rest| stride > 0 && count - 1 > rest / stride) {
            bail!("{count} elements reach past the end of buffer view {view}");
        }
        Ok(())
    }

    fn check_accessor(&self, accessor: &Accessor) -> Result<()> {
        let size = accessor.shape.element_size(accessor.component);
        if let Some(view) = accessor.view {
            let stride = self
                .buffer_views
                .get(view)
                .and_then(|view| view.byte_stride);
            let layout = [size, stride.unwrap_or(size)];
            self.check_elements_fit(view, accessor.byte_offset, accessor.count, layout)?;
        }
        if let Some(sparse) = &accessor.sparse {
            let index_size = sparse.index_component.size();
            let indices = [index_size, index_size];
            self.check_elements_fit(
                sparse.indices_view,
                sparse.indices_offset,
                sparse.count,
                indices,
            )?;
            let values = [size, size];
            self.check_elements_fit(
                sparse.values_view,
                sparse.values_offset,
                sparse.count,
                values,
            )?;
        }
        Ok(())
    }

    /// Whatever passes can be visited.
    fn check_accessors_fit_their_data(&self) -> Result<()> {
        for (index, accessor) in self.accessors.iter().enumerate() {
            self.check_accessor(accessor)
                .context(format_args!("accessor {index}"))?;
        }
        Ok(())
    }

    fn view_bytes(&self, view: usize) -> &[u8] {
        let view = &self.buffer_views[view];
        &self.buffers[view.buffer][view.byte_offset..][..view.byte_length]
    }

    /// The bytes of a view; `Err` says what is wrong with it.
    pub fn find_view_bytes(&self, index: usize) -> Result<&[u8]> {
        let view = self.buffer_views.get(index);
        let Some((view, buffer)) =
            view.and_then(|view| Some((view, self.buffers.get(view.buffer)?)))
        else {
            return Err(Error::invalid(format!(
                "buffer view {index} does not exist"
            )));
        };
        buffer
            .get(view.byte_offset..)
            .and_then(|rest| rest.get(..view.byte_length))
            .ok_or_else(|| {
                Error::invalid(format!(
                    "buffer view {index} reaches past the end of its buffer"
                ))
            })
    }

    /// Whether the elements have this many components.
    pub fn is_shaped<const COUNT: usize>(accessor: &Accessor) -> bool {
        accessor.shape == Shape::of_count(COUNT)
    }

    /// Calls `visit` with every element and its index.
    pub fn visit<N: Number, const COUNT: usize>(
        &self,
        accessor: &Accessor,
        mut visit: impl FnMut(usize, [N; COUNT]),
    ) {
        let element_size = accessor.shape.element_size(accessor.component);
        let plain = accessor.view.map(|view| {
            let stride = self.buffer_views[view].byte_stride.unwrap_or(element_size);
            (&self.view_bytes(view)[accessor.byte_offset..], stride)
        });
        let read = |bytes: &[u8]| read_element(accessor.component, bytes, accessor.normalized);
        let read_plain = |index: usize| match plain {
            Some((bytes, stride)) => read(&bytes[stride * index..]),
            None => [N::default(); COUNT],
        };
        let Some(sparse) = accessor.sparse.as_ref().filter(|sparse| sparse.count > 0) else {
            for index in 0..accessor.count {
                visit(index, read_plain(index));
            }
            return;
        };
        let indices = &self.view_bytes(sparse.indices_view)[sparse.indices_offset..];
        let values = &self.view_bytes(sparse.values_view)[sparse.values_offset..];
        let sparse_index = |at: usize| {
            let [index] = read_element::<u32, 1>(
                sparse.index_component,
                &indices[at * sparse.index_component.size()..],
                false,
            );
            index as usize
        };
        let mut next = sparse_index(0);
        let mut visited = 0;
        for index in 0..accessor.count {
            if index != next {
                visit(index, read_plain(index));
                continue;
            }
            visit(index, read(&values[element_size * visited..]));
            visited += 1;
            if visited < sparse.count {
                next = sparse_index(visited);
            }
        }
    }
}

/// Reads members the way fastgltf does: a missing one may be fine, one of a wrong type is not.
#[derive(Clone, Copy)]
struct Object<'a>(&'a Json);

impl<'a> Object<'a> {
    fn of(value: &'a Json) -> Result<Self> {
        if value.is_object() {
            Ok(Self(value))
        } else {
            invalid()
        }
    }

    fn optional<T>(
        self,
        key: &str,
        convert: impl FnOnce(&'a Json) -> Option<T>,
    ) -> Result<Option<T>> {
        match self.0.find(key) {
            None => Ok(None),
            Some(value) => convert(value).map_or_else(invalid, |value| Ok(Some(value))),
        }
    }

    fn required<T>(self, key: &str, convert: impl FnOnce(&'a Json) -> Option<T>) -> Result<T> {
        self.optional(key, convert)?.map_or_else(invalid, Ok)
    }

    fn index(self, key: &str) -> Result<Option<usize>> {
        let index = self.optional(key, Json::as_u64)?;
        index.map(checked_index).transpose()
    }

    fn required_index(self, key: &str) -> Result<usize> {
        self.index(key)?.map_or_else(invalid, Ok)
    }

    fn size_or_zero(self, key: &str) -> Result<usize> {
        Ok(self.optional(key, Json::as_usize)?.unwrap_or(0))
    }

    fn number(self, key: &str) -> Result<Option<f32>> {
        self.optional(key, Json::as_f64)?.map(finite).transpose()
    }

    fn elements(self, key: &str) -> Result<Option<&'a [Json]>> {
        self.optional(key, |value| value.is_array().then(|| value.elements()))
    }

    fn numbers<const COUNT: usize>(self, key: &str) -> Result<Option<[f32; COUNT]>> {
        let Some(elements) = self.elements(key)? else {
            return Ok(None);
        };
        let Ok(elements): std::result::Result<&[Json; COUNT], _> = elements.try_into() else {
            return invalid();
        };
        let mut numbers = [0.0; COUNT];
        for (number, element) in numbers.iter_mut().zip(elements) {
            *number = element.as_f64().map_or_else(invalid, finite)?;
        }
        Ok(Some(numbers))
    }

    fn object(self, key: &str) -> Result<Option<Object<'a>>> {
        self.optional(key, |value| value.is_object().then_some(Object(value)))
    }

    fn name(self) -> String {
        self.0.str_or("name", "").to_owned()
    }

    fn indices(self, key: &str) -> Result<Option<Vec<usize>>> {
        let Some(elements) = self.elements(key)? else {
            return Ok(None);
        };
        elements
            .iter()
            .map(|element| element.as_u64().map_or_else(invalid, checked_index))
            .collect::<Result<_>>()
            .map(Some)
    }
}

fn checked_index(index: u64) -> Result<usize> {
    usize::try_from(index)
        .ok()
        .filter(|&index| index != usize::MAX)
        .map_or_else(|| refuse(OUT_OF_RANGE), Ok)
}

fn finite(value: f64) -> Result<f32> {
    let narrowed = value as f32;
    if narrowed.is_finite() {
        Ok(narrowed)
    } else {
        invalid()
    }
}

fn read_all<T>(root: &Json, key: &str, read: impl Fn(Object) -> Result<T>) -> Result<Vec<T>> {
    let elements = Object(root).elements(key)?.unwrap_or(&[]);
    elements
        .iter()
        .map(|element| read(Object::of(element)?))
        .collect()
}

/// The parts of a URI that the reader needs.
struct Uri<'a> {
    scheme: &'a str,
    has_host: bool,
    path: &'a str,
}

fn split_uri(uri: &str) -> Result<Uri<'_>> {
    if uri.is_empty() {
        return refuse(INVALID_URI);
    }
    let is_scheme = |text: &str| {
        text.starts_with(|c: char| c.is_ascii_alphabetic())
            && text
                .chars()
                .all(|c| c.is_ascii_alphanumeric() || matches!(c, '+' | '-' | '.'))
    };
    let (scheme, mut rest) = uri
        .split_once(':')
        .filter(|(scheme, _)| is_scheme(scheme))
        .unwrap_or(("", uri));
    let mut has_host = false;
    if let Some(after) = rest.strip_prefix("//") {
        let end = after.find(['/', '?', '#']).unwrap_or(after.len());
        let host = after[..end].rsplit('@').next().unwrap_or("");
        if let Some(address) = host.strip_prefix('[') {
            let after_address = address.split_once(']').map(|(_, after)| after);
            if !after_address.is_some_and(|after| after.is_empty() || after.starts_with(':')) {
                return refuse(INVALID_URI);
            }
        }
        has_host = !host.is_empty() && !host.starts_with(':');
        rest = &after[end..];
    }
    let path = if scheme == "data" {
        rest
    } else {
        rest.split(['?', '#']).next().unwrap_or("")
    };
    Ok(Uri {
        scheme,
        has_host,
        path,
    })
}

fn decode_percents(path: &str) -> PathBuf {
    let mut bytes = path.as_bytes().to_vec();
    let mut at = 0;
    while at + 2 < bytes.len() {
        let digit = |byte: u8| char::from(byte).to_digit(16);
        if bytes[at] == b'%'
            && let (Some(high), Some(low)) = (digit(bytes[at + 1]), digit(bytes[at + 2]))
        {
            bytes.splice(at..at + 3, [(high * 16 + low) as u8]);
        }
        at += 1;
    }
    PathBuf::from(String::from_utf8_lossy(&bytes).into_owned())
}

/// The local file of a URI; none for one inside the file itself or elsewhere.
pub fn uri_file(uri: &str) -> Option<PathBuf> {
    let parts = split_uri(uri).ok()?;
    let is_local = parts.scheme.is_empty() || (parts.scheme == "file" && !parts.has_host);
    is_local.then(|| decode_percents(parts.path))
}

fn decode_base64(encoded: &str) -> Option<Vec<u8>> {
    let encoded = encoded.as_bytes();
    if encoded.len() < 4 || !encoded.len().is_multiple_of(4) {
        return None;
    }
    let padding = encoded
        .iter()
        .rev()
        .take(2)
        .take_while(|&&byte| byte == b'=')
        .count();
    let mut decoded = Vec::with_capacity(encoded.len() / 4 * 3);
    for group in encoded[..encoded.len() - padding].chunks(4) {
        let mut bits = 0u32;
        for &byte in group {
            let value = match byte {
                b'A'..=b'Z' => byte - b'A',
                b'a'..=b'z' => byte - b'a' + 26,
                b'0'..=b'9' => byte - b'0' + 52,
                b'+' => 62,
                b'/' => 63,
                _ => return None,
            };
            bits = bits << 6 | u32::from(value);
        }
        bits <<= 6 * (4 - group.len());
        decoded.extend_from_slice(&bits.to_be_bytes()[1..group.len()]);
    }
    Some(decoded)
}

/// The bytes that a URI names; none for a URI that is no local file.
fn load_uri(uri: &str, directory: &Path) -> Result<Option<Vec<u8>>> {
    let parts = split_uri(uri)?;
    if parts.scheme == "data" {
        let (kind, encoded) = parts.path.split_once(',').unwrap_or(("", ""));
        let encoding = kind.split_once(';').map_or("", |(_, encoding)| encoding);
        let decoded = if encoding == "base64" {
            decode_base64(encoded)
        } else {
            None
        };
        return decoded.map_or_else(|| refuse(INVALID_URI), |decoded| Ok(Some(decoded)));
    }
    let Some(file) = uri_file(uri) else {
        return Ok(None);
    };
    let file = directory.join(file);
    if !file.exists() {
        return refuse(MISSING_FILE);
    }
    read_file(&file).map(Some).or_else(|_| refuse(INVALID_URI))
}

fn parse_version(version: &str) -> Result<[u32; 2]> {
    let number = |digits: &str| {
        let is_plain = digits.bytes().all(|byte| byte.is_ascii_digit())
            && (digits.len() == 1 || !digits.starts_with('0'));
        digits
            .parse::<u32>()
            .ok()
            .filter(|&number| is_plain && number <= 999_999_999)
    };
    let parts = version
        .split_once('.')
        .and_then(|(major, minor)| Some([number(major)?, number(minor)?]));
    parts.map_or_else(|| refuse(INVALID_VERSION), Ok)
}

fn check_asset_info(root: &Json) -> Result<()> {
    let Some(info) = root.find("asset") else {
        return refuse(MISSING_FIELD);
    };
    if !info.is_object() {
        return refuse(INVALID_JSON);
    }
    let Some(version) = info.find("version") else {
        return refuse(MISSING_FIELD);
    };
    let version = version
        .as_str()
        .map_or_else(|| refuse(INVALID_VERSION), parse_version)?;
    let min_version = info.find("minVersion").map(|min| {
        min.as_str()
            .map_or_else(|| refuse(INVALID_VERSION), parse_version)
    });
    if version[0] != 2 || min_version.transpose()?.is_some_and(|min| min > [2, 0]) {
        return refuse(UNSUPPORTED_VERSION);
    }
    Ok(())
}

fn check_required_extensions(root: &Json) -> Result<()> {
    // Extensions that fastgltf knows and the cooker does not read.
    let is_known = |name: &str| {
        name.starts_with("KHR_materials_")
            || name.starts_with("KHR_texture_")
            || name.starts_with("EXT_texture_")
            || name.starts_with("MSFT_")
            || matches!(
                name,
                "KHR_draco_mesh_compression"
                    | "KHR_lights_punctual"
                    | "KHR_implicit_shapes"
                    | "KHR_physics_rigid_bodies"
                    | "KHR_accessor_float64"
                    | "KHR_meshopt_compression"
                    | "EXT_meshopt_compression"
                    | "EXT_mesh_gpu_instancing"
            )
    };
    for extension in root.get("extensionsRequired").elements() {
        let Some(name) = extension.as_str() else {
            return invalid();
        };
        if !READ_EXTENSIONS.contains(&name) {
            return refuse(if is_known(name) {
                NOT_ENABLED_EXTENSION
            } else {
                UNKNOWN_EXTENSION
            });
        }
    }
    Ok(())
}

fn read_accessor(object: Object) -> Result<Accessor> {
    const DOUBLE: u64 = 5130;
    let code = object.required("componentType", Json::as_u64)?;
    let component = Component::from_code(code);
    let shape = object.required("type", |value| value.as_str().and_then(Shape::from_name))?;
    let normalized = object
        .optional("normalized", Json::as_bool)?
        .unwrap_or(false);
    if code == DOUBLE
        || normalized && matches!(component, Component::U32 | Component::F32 | Component::F16)
    {
        return invalid();
    }
    for key in ["max", "min"] {
        if let Some(bounds) = object.elements(key)?
            && (bounds.len() != shape.component_count() || !bounds.iter().all(Json::is_number))
        {
            return invalid();
        }
    }
    let sparse = object.0.get("sparse");
    let sparse = if sparse.is_object() {
        Some(read_sparse(Object(sparse))?)
    } else {
        None
    };
    let view = object
        .0
        .get("bufferView")
        .as_u64()
        .map(checked_index)
        .transpose()?;
    Ok(Accessor {
        component,
        shape,
        count: object.required("count", Json::as_usize)?,
        view,
        byte_offset: object.size_or_zero("byteOffset")?,
        normalized,
        sparse,
    })
}

fn read_sparse(object: Object) -> Result<Sparse> {
    let indices = object.object("indices")?.map_or_else(invalid, Ok)?;
    let values = object.object("values")?.map_or_else(invalid, Ok)?;
    let index_component = Component::from_code(indices.required("componentType", Json::as_u64)?);
    if index_component == Component::Invalid {
        return invalid();
    }
    Ok(Sparse {
        count: object.required("count", Json::as_usize)?,
        indices_view: indices.required_index("bufferView")?,
        indices_offset: indices.size_or_zero("byteOffset")?,
        index_component,
        values_view: values.required_index("bufferView")?,
        values_offset: values.size_or_zero("byteOffset")?,
    })
}

fn read_buffer_view(object: Object) -> Result<BufferView> {
    object.required("byteLength", Json::as_usize)?;
    Ok(BufferView {
        buffer: object.required_index("buffer")?,
        byte_offset: object.size_or_zero("byteOffset")?,
        byte_length: object.size_or_zero("byteLength")?,
        byte_stride: object.index("byteStride")?,
    })
}

fn read_buffers(
    root: &Json,
    glb_buffer: Option<Vec<u8>>,
    directory: &Path,
) -> Result<Vec<Vec<u8>>> {
    let mut glb_buffer = glb_buffer;
    let elements = Object(root).elements("buffers")?.unwrap_or(&[]);
    let mut buffers = Vec::with_capacity(elements.len());
    for (index, element) in elements.iter().enumerate() {
        let object = Object::of(element)?;
        object.required("byteLength", Json::as_u64)?;
        buffers.push(match element.get("uri").as_str() {
            Some(uri) => load_uri(uri, directory)?.unwrap_or_default(),
            None if index == 0 => glb_buffer.take().map_or_else(invalid, Ok)?,
            None => return invalid(),
        });
    }
    Ok(buffers)
}

fn read_image(object: Object, directory: &Path) -> Result<ImageSource> {
    let view = object.0.get("bufferView");
    if let Some(uri) = object.0.get("uri").as_str() {
        if object.0.contains("bufferView") {
            return invalid();
        }
        return Ok(load_uri(uri, directory)?.map_or(ImageSource::Foreign, ImageSource::Bytes));
    }
    let Some(view) = view.as_u64() else {
        return invalid();
    };
    if !object.0.get("mimeType").is_string() {
        return invalid();
    }
    Ok(ImageSource::View(checked_index(view)?))
}

fn read_texture_info(
    parent: Object,
    key: &str,
    amount_key: Option<&str>,
) -> Result<Option<TextureInfo>> {
    let Some(info) = parent.object(key)? else {
        return Ok(None);
    };
    let amount = amount_key
        .map(|key| info.number(key))
        .transpose()?
        .flatten();
    let transform = info.0.get("extensions").get("KHR_texture_transform");
    Ok(Some(TextureInfo {
        texture: info.required_index("index")?,
        uv_set: info.index("texCoord")?.unwrap_or(0),
        has_transform: transform.is_object(),
        amount: amount.unwrap_or(1.0),
    }))
}

fn read_material(object: Object) -> Result<GltfMaterial> {
    let none = Json::object();
    let pbr = Object(
        object
            .0
            .find("pbrMetallicRoughness")
            .filter(|pbr| pbr.is_object())
            .unwrap_or(&none),
    );
    let mut base_color = [1.0; 4];
    if let Some(elements) = pbr.elements("baseColorFactor").ok().flatten() {
        for (index, component) in base_color.iter_mut().enumerate() {
            *component = elements
                .get(index)
                .and_then(Json::as_f64)
                .map_or_else(invalid, finite)?;
        }
    }
    let extensions = Object(
        object
            .0
            .find("extensions")
            .filter(|value| value.is_object())
            .unwrap_or(&none),
    );
    let emissive_strength = extensions.object("KHR_materials_emissive_strength")?;
    let ior = extensions.object("KHR_materials_ior")?;
    let specular = extensions
        .object("KHR_materials_specular")?
        .map(|specular| {
            let mut color = [1.0; 3];
            for (index, element) in specular
                .elements("specularColorFactor")?
                .unwrap_or(&[])
                .iter()
                .enumerate()
            {
                let Some(component) = color.get_mut(index) else {
                    return invalid();
                };
                *component = element.as_f64().map_or_else(invalid, finite)?;
            }
            Ok((specular.number("specularFactor")?.unwrap_or(1.0), color))
        });
    let clearcoat = extensions
        .object("KHR_materials_clearcoat")?
        .map(|clearcoat| {
            let factor = clearcoat.number("clearcoatFactor")?.unwrap_or(0.0);
            Ok([
                factor,
                clearcoat.number("clearcoatRoughnessFactor")?.unwrap_or(0.0),
            ])
        });
    let alpha_mode = object.optional("alphaMode", |value| match value.as_str()? {
        "OPAQUE" => Some(AlphaMode::Opaque),
        "MASK" => Some(AlphaMode::Mask),
        "BLEND" => Some(AlphaMode::Blend),
        _ => None,
    })?;
    Ok(GltfMaterial {
        name: object.name(),
        base_color,
        metallic: pbr.number("metallicFactor")?.unwrap_or(1.0),
        roughness: pbr.number("roughnessFactor")?.unwrap_or(1.0),
        base_color_texture: read_texture_info(pbr, "baseColorTexture", None)?,
        metallic_roughness_texture: read_texture_info(pbr, "metallicRoughnessTexture", None)?,
        normal_texture: read_texture_info(object, "normalTexture", Some("scale"))?,
        occlusion_texture: read_texture_info(object, "occlusionTexture", Some("strength"))?,
        emissive_texture: read_texture_info(object, "emissiveTexture", None)?,
        emissive: object.numbers("emissiveFactor")?.unwrap_or([0.0; 3]),
        emissive_strength: emissive_strength
            .map(|e| e.number("emissiveStrength"))
            .transpose()?
            .flatten()
            .unwrap_or(1.0),
        alpha_mode: alpha_mode.unwrap_or(AlphaMode::Opaque),
        alpha_cutoff: object.number("alphaCutoff")?.unwrap_or(0.5),
        double_sided: object
            .optional("doubleSided", Json::as_bool)?
            .unwrap_or(false),
        unlit: extensions.object("KHR_materials_unlit")?.is_some(),
        ior: ior
            .map(|ior| ior.number("ior"))
            .transpose()?
            .flatten()
            .unwrap_or(1.5),
        specular: specular.transpose()?,
        clearcoat: clearcoat.transpose()?,
    })
}

fn read_attributes(value: &Json) -> Result<Attributes> {
    if !value.is_object() {
        return invalid();
    }
    let entry = |(name, accessor): (&String, &Json)| {
        Ok((
            name.clone(),
            accessor.as_u64().map_or_else(invalid, checked_index)?,
        ))
    };
    value
        .members()
        .iter()
        .map(entry)
        .collect::<Result<_>>()
        .map(Attributes)
}

fn read_primitive(object: Object) -> Result<Primitive> {
    const TRIANGLES: u64 = 4;
    const LAST_MODE: u64 = 6;
    let mode = object.optional("mode", Json::as_u64)?.unwrap_or(TRIANGLES);
    if mode > LAST_MODE {
        return invalid();
    }
    Ok(Primitive {
        attributes: read_attributes(object.0.get("attributes"))?,
        targets: object
            .0
            .get("targets")
            .elements()
            .iter()
            .map(read_attributes)
            .collect::<Result<_>>()?,
        is_triangles: mode == TRIANGLES,
        indices: object.index("indices")?,
        material: object.index("material")?,
    })
}

fn read_mesh(object: Object) -> Result<Mesh> {
    let primitives = object.elements("primitives")?.unwrap_or(&[]);
    if primitives.is_empty() {
        return invalid();
    }
    for weight in object.elements("weights")?.unwrap_or(&[]) {
        weight.as_f64().map_or_else(invalid, finite)?;
    }
    let primitives = primitives
        .iter()
        .map(|primitive| read_primitive(Object::of(primitive)?))
        .collect::<Result<_>>()?;
    Ok(Mesh { primitives })
}

/// Splits a matrix as fastgltf does.
fn decompose(columns: [f32; 16]) -> Transform {
    let mut matrix = Mat4::from_cols_array(&columns)
        .0
        .map(plana_core::math::Vec4::to_array);
    let translation = [matrix[3][0], matrix[3][1], matrix[3][2]];
    let length = |c: [f32; 4]| (c[0] * c[0] + c[1] * c[1] + c[2] * c[2] + c[3] * c[3]).sqrt();
    let scale = [length(matrix[0]), length(matrix[1]), length(matrix[2])];
    if scale.contains(&0.0) {
        return Transform {
            translation,
            rotation_xyzw: [0.0, 0.0, 0.0, 1.0],
            scale,
        };
    }
    for (column, scale) in matrix.iter_mut().zip(scale) {
        *column = column.map(|component| component / scale);
    }
    let [m0, m1, m2, _] = matrix;
    let half_root = |squared: f32| f64::from(max(0.0, squared)).sqrt() as f32 / 2.0;
    Transform {
        translation,
        rotation_xyzw: [
            half_root(1.0 + m0[0] - m1[1] - m2[2]).copysign(m1[2] - m2[1]),
            half_root(1.0 - m0[0] + m1[1] - m2[2]).copysign(m2[0] - m0[2]),
            half_root(1.0 - m0[0] - m1[1] + m2[2]).copysign(m0[1] - m1[0]),
            half_root(1.0 + m0[0] + m1[1] + m2[2]),
        ],
        scale,
    }
}

fn read_node(object: Object) -> Result<Node> {
    let transform = match object.numbers("matrix")? {
        Some(matrix) => decompose(matrix),
        None => Transform {
            translation: object.numbers("translation")?.unwrap_or([0.0; 3]),
            rotation_xyzw: object.numbers("rotation")?.unwrap_or([0.0, 0.0, 0.0, 1.0]),
            scale: object.numbers("scale")?.unwrap_or([1.0; 3]),
        },
    };
    Ok(Node {
        name: object.name(),
        mesh: object.index("mesh")?,
        skin: object.index("skin")?,
        children: object.indices("children")?.unwrap_or_default(),
        transform,
    })
}

fn read_animation(object: Object) -> Result<GltfAnimation> {
    let read_channel = |channel: &Json| {
        let channel = Object::of(channel)?;
        let target = channel.object("target")?.map_or_else(invalid, Ok)?;
        Ok(AnimationChannel {
            sampler: channel.required_index("sampler")?,
            node: target.index("node")?,
            path: match target.required("path", Json::as_str)? {
                "rotation" => Path3d::Rotation,
                "scale" => Path3d::Scale,
                "weights" => Path3d::Weights,
                _ => Path3d::Translation,
            },
        })
    };
    let read_sampler = |sampler: &Json| {
        let sampler = Object::of(sampler)?;
        Ok(AnimationSampler {
            input: sampler.required_index("input")?,
            output: sampler.required_index("output")?,
            interpolation: match sampler.0.str_or("interpolation", "LINEAR") {
                "LINEAR" => KeyInterpolation::Linear,
                "STEP" => KeyInterpolation::Step,
                "CUBICSPLINE" => KeyInterpolation::CubicSpline,
                _ => return invalid(),
            },
        })
    };
    let channels = object.elements("channels")?.map_or_else(invalid, Ok)?;
    let samplers = object.elements("samplers")?.map_or_else(invalid, Ok)?;
    Ok(GltfAnimation {
        name: object.name(),
        channels: channels.iter().map(read_channel).collect::<Result<_>>()?,
        samplers: samplers.iter().map(read_sampler).collect::<Result<_>>()?,
    })
}

impl Gltf {
    /// `validateAccessorBounds`, which fastgltf calls only for the positions it makes indices for.
    fn are_bounds_valid(&self, accessor: &Accessor) -> bool {
        let element_size = accessor.shape.element_size(accessor.component);
        if accessor.count < 1 || element_size == 0 {
            return false;
        }
        let Some(view) = accessor.view else {
            return true;
        };
        let Some(view) = self.buffer_views.get(view) else {
            return false;
        };
        let Some(buffer) = self.buffers.get(view.buffer) else {
            return false;
        };
        let is_stride_valid = view
            .byte_stride
            .is_none_or(|stride| (4..=252).contains(&stride) && stride.is_multiple_of(4));
        let after_first = view
            .byte_length
            .checked_sub(accessor.byte_offset)
            .and_then(|rest| rest.checked_sub(element_size));
        let stride = view.byte_stride.unwrap_or(element_size);
        is_stride_valid
            && after_first.is_some_and(|rest| accessor.count - 1 <= rest / stride)
            && buffer
                .len()
                .checked_sub(view.byte_offset)
                .is_some_and(|rest| view.byte_length <= rest)
    }

    /// Gives a primitive without indices the indices 0, 1, 2 and so on.
    fn generate_indices(&mut self) -> Result<()> {
        let mut meshes = std::mem::take(&mut self.meshes);
        for primitive in meshes.iter_mut().flat_map(|mesh| &mut mesh.primitives) {
            if primitive.indices.is_some() {
                continue;
            }
            let positions = primitive
                .attributes
                .accessor("POSITION")
                .and_then(|index| self.accessors.get(index));
            let Some(positions) = positions.filter(|positions| self.are_bounds_valid(positions))
            else {
                return invalid();
            };
            let count = positions.count;
            let indices: Vec<u8> = (0..count)
                .flat_map(|index| (index as u32).to_le_bytes())
                .collect();
            primitive.indices = Some(self.accessors.len());
            self.accessors.push(Accessor {
                component: Component::U32,
                shape: Shape::Scalar,
                count,
                view: Some(self.buffer_views.len()),
                byte_offset: 0,
                normalized: false,
                sparse: None,
            });
            self.buffer_views.push(BufferView {
                buffer: self.buffers.len(),
                byte_offset: 0,
                byte_length: indices.len(),
                byte_stride: None,
            });
            self.buffers.push(indices);
        }
        self.meshes = meshes;
        Ok(())
    }

    fn from_json(root: &Json, glb_buffer: Option<Vec<u8>>, directory: &Path) -> Result<Self> {
        check_asset_info(root)?;
        check_required_extensions(root)?;
        let read_skin = |skin: Object| {
            skin.index("skeleton")?;
            Ok(Skin {
                joints: skin.indices("joints")?.map_or_else(invalid, Ok)?,
                inverse_bind_matrices: skin.index("inverseBindMatrices")?,
            })
        };
        let mut gltf = Self {
            accessors: read_all(root, "accessors", read_accessor)?,
            buffer_views: read_all(root, "bufferViews", read_buffer_view)?,
            buffers: read_buffers(root, glb_buffer, directory)?,
            images: read_all(root, "images", |image| read_image(image, directory))?,
            textures: read_all(root, "textures", |texture| texture.index("source"))?,
            materials: read_all(root, "materials", read_material)?,
            meshes: read_all(root, "meshes", read_mesh)?,
            nodes: read_all(root, "nodes", read_node)?,
            skins: read_all(root, "skins", read_skin)?,
            animations: read_all(root, "animations", read_animation)?,
            scenes: read_all(root, "scenes", |scene| {
                Ok(scene.indices("nodes")?.unwrap_or_default())
            })?,
            default_scene: Object(root).index("scene")?,
        };
        gltf.generate_indices()?;
        gltf.check_accessors_fit_their_data()?;
        Ok(gltf)
    }

    /// Reads a file's bytes; what it names beside itself is looked for in the directory.
    pub fn parse(bytes: &[u8], directory: &Path) -> Result<Self> {
        const GLB_MAGIC: &[u8] = b"glTF";
        if bytes.starts_with(GLB_MAGIC) {
            return Self::parse_glb(bytes, directory);
        }
        if bytes
            .iter()
            .take(4)
            .find(|&&byte| byte != b' ')
            .is_none_or(|&byte| byte != b'{')
        {
            return refuse(INVALID_FILE);
        }
        Json::parse(bytes).map_or_else(
            |_| refuse(INVALID_JSON),
            |root| Self::from_json(&root, None, directory),
        )
    }

    fn parse_glb(bytes: &[u8], directory: &Path) -> Result<Self> {
        const HEADER_BYTES: usize = 12;
        const CHUNK_HEADER_BYTES: usize = 8;
        const JSON_CHUNK: u32 = 0x4E4F_534A;
        const BINARY_CHUNK: u32 = 0x004E_4942;
        let word = |at: usize| read_pod::<u32>(bytes, at);
        let Some([version, length, json_length, json_kind]) = word(4)
            .zip(word(8))
            .zip(word(12).zip(word(16)))
            .map(|((a, b), (c, d))| [a, b, c, d])
        else {
            return refuse(INVALID_GLB);
        };
        if version != 2 {
            return refuse(UNSUPPORTED_VERSION);
        }
        let json_begin = HEADER_BYTES + CHUNK_HEADER_BYTES;
        let json = bytes[json_begin..].get(..json_length as usize);
        let Some(json) = json.filter(|_| length as usize <= bytes.len() && json_kind == JSON_CHUNK)
        else {
            return refuse(INVALID_GLB);
        };
        let root = Json::parse(json).or_else(|_| refuse(INVALID_JSON))?;
        let binary_header = json_begin + json.len();
        let binary_begin = binary_header + CHUNK_HEADER_BYTES;
        let mut binary = None;
        if length as usize > binary_begin {
            if word(binary_header + 4) != Some(BINARY_CHUNK) {
                return refuse(INVALID_GLB);
            }
            let binary_length = word(binary_header).unwrap_or(0) as usize;
            if binary_length != 0 {
                let Some(chunk) = bytes[binary_begin..].get(..binary_length) else {
                    return refuse(INVALID_GLB);
                };
                binary = Some(chunk.to_vec());
            }
        }
        Self::from_json(&root, binary, directory)
    }
}
