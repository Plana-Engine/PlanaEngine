//! Makes Rust structs of the ones that `GpuTypes.slang` gives the shaders, with the same defaults and the memory layout
//! that shader buffers have everywhere (std430, which is also that of WGSL). Where a field has to start later than Rust
//! would put it, it writes padding in front.

use std::collections::HashMap;
use std::fmt::Write;
use std::path::Path;

fn main() {
    let path = "shaders/GpuTypes.slang";
    println!("cargo::rerun-if-changed={path}");
    let mut rust = String::new();
    translate(&std::fs::read_to_string(path).unwrap(), &mut rust);
    let folder = std::env::var("OUT_DIR").unwrap();
    std::fs::write(Path::new(&folder).join("gpu_types.rs"), rust).unwrap();
}

/// Takes the constants, enums and structs of a file and passes over its functions.
fn translate(slang: &str, rust: &mut String) {
    let code: String = slang
        .lines()
        .map(|line| line.split("//").next().unwrap_or("").trim_end())
        .collect::<Vec<_>>()
        .join("\n");
    let mut rest = code.as_str();
    let mut layouts = Layouts::default();
    while !rest.is_empty() {
        let line = rest.lines().next().unwrap_or("");
        let body = || {
            let start = rest.find('{').unwrap() + 1;
            &rest[start..rest.find("\n}").unwrap()]
        };
        if let Some(constant) = line.strip_prefix("static const ") {
            write_constant(constant, rust);
            layouts.add_constant(constant);
        } else if let Some(head) = line.strip_prefix("enum class ") {
            let name = head.split(' ').next().unwrap();
            write_enum(name, body(), rust);
            layouts.structs.insert(name.to_owned(), WORD);
        } else if let Some(name) = line
            .strip_suffix(" {")
            .and_then(|l| l.strip_prefix("struct "))
        {
            write_struct(name, body(), &mut layouts, rust);
        }
        rest = rest.get(line.len() + 1..).unwrap_or("");
    }
    let offsets = layouts.offsets;
    write!(
        rust,
        "#[cfg(test)]\nconst STRUCTS: &[(&str, usize, &[(&str, usize)])] = &[\n{offsets}];\n"
    )
    .unwrap();
}

fn write_constant(constant: &str, rust: &mut String) {
    let Some((declaration, value)) = constant.split_once(" = ") else {
        return;
    };
    let mut words = declaration.split(' ');
    let (Some(kind @ ("u32" | "f32" | "i32")), Some(name)) = (words.next(), words.next()) else {
        return;
    };
    let name = snake_case(name).to_uppercase();
    let value = rust_value(kind, value.trim_end_matches(';'));
    writeln!(rust, "pub const {name}: {kind} = {value};").unwrap();
}

fn write_enum(name: &str, body: &str, rust: &mut String) {
    writeln!(
        rust,
        "#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, bytemuck::NoUninit)]\n#[repr(u32)]\npub enum {name} {{"
    )
    .unwrap();
    let variants = body.split(',').map(str::trim).filter(|v| !v.is_empty());
    for (index, variant) in variants.enumerate() {
        let default = if index == 0 { "#[default] " } else { "" };
        writeln!(rust, "    {default}{variant},").unwrap();
    }
    rust.push_str("}\n");
}

/// In bytes.
#[derive(Clone, Copy)]
struct Layout {
    size: usize,
    alignment: usize,
}

const WORD: Layout = Layout {
    size: 4,
    alignment: 4,
};

/// Of what the file has declared so far.
#[derive(Default)]
struct Layouts {
    structs: HashMap<String, Layout>,
    lengths: HashMap<String, usize>,
    /// Rust code for the test that asks the Slang compiler whether it agrees.
    offsets: String,
}

impl Layouts {
    /// Those that the length of an array may name.
    fn add_constant(&mut self, constant: &str) {
        if let Some((declaration, value)) = constant.split_once(" = ")
            && let Some(name) = declaration.strip_prefix("u32 ")
            && let Ok(length) = value.trim_end_matches(['u', ';']).parse()
        {
            self.lengths.insert(name.to_owned(), length);
        }
    }

    fn of(&self, kind: &str) -> Layout {
        if let Some((element, count)) = array_of(kind) {
            let Layout { size, alignment } = self.of(element);
            let count = count.parse().unwrap_or_else(|_| self.lengths[count]);
            return Layout {
                size: size.next_multiple_of(alignment) * count,
                alignment,
            };
        }
        let (size, alignment) = match kind {
            // The enum comes from `RenderModes.slang`.
            "u32" | "i32" | "f32" | "VisualizationMode" => return WORD,
            "Vec2" | "IVec2" | "UVec2" => (8, 8),
            "Vec3" => (12, 16),
            "Vec4" | "UVec4" => (16, 16),
            "Mat4" => (64, 16),
            name => return self.structs[name],
        };
        Layout { size, alignment }
    }
}

#[derive(Default)]
struct Fields {
    /// Name, type and default value.
    list: Vec<(String, String, String)>,
    bytes: usize,
}

impl Fields {
    fn pad_to(&mut self, alignment: usize) {
        let words = (self.bytes.next_multiple_of(alignment) - self.bytes) / WORD.size;
        if words > 0 {
            let earlier = self.list.iter().filter(|f| f.0.starts_with("padding"));
            let name = format!("padding{}", earlier.count());
            let kind = format!("[u32; {words}]");
            self.list.push((name, kind, format!("[0; {words}]")));
            self.bytes += words * WORD.size;
        }
    }
}

fn write_struct(name: &str, body: &str, layouts: &mut Layouts, rust: &mut String) {
    let mut fields = Fields::default();
    let mut alignment = WORD.alignment;
    let mut offsets = String::new();
    for field in body.split(';').map(str::trim).filter(|f| !f.is_empty()) {
        let (declaration, value) = field.split_once(" = ").unwrap_or((field, "{}"));
        let (kind, field) = declaration.rsplit_once(' ').unwrap();
        let layout = layouts.of(kind);
        let in_rust = snake_case(field);
        write!(
            offsets,
            "(\"{field}\", std::mem::offset_of!({name}, {in_rust})), "
        )
        .unwrap();
        fields.pad_to(layout.alignment);
        fields.bytes += layout.size;
        alignment = alignment.max(layout.alignment);
        let value = rust_value(kind, value);
        fields.list.push((in_rust, rust_type(kind), value));
    }
    fields.pad_to(alignment);
    let layout = Layout {
        size: fields.bytes,
        alignment,
    };
    layouts.structs.insert(name.to_owned(), layout);
    writeln!(
        layouts.offsets,
        "    (\"{name}\", size_of::<{name}>(), &[{offsets}]),"
    )
    .unwrap();
    writeln!(
        rust,
        "#[derive(Clone, Copy, Debug, PartialEq, bytemuck::NoUninit)]\n#[repr(C)]\npub struct {name} {{"
    )
    .unwrap();
    for (field, kind, _) in &fields.list {
        writeln!(rust, "    pub {field}: {kind},").unwrap();
    }
    writeln!(
        rust,
        "}}\nimpl Default for {name} {{\n    fn default() -> Self {{\n        Self {{"
    )
    .unwrap();
    for (field, _, value) in &fields.list {
        writeln!(rust, "            {field}: {value},").unwrap();
    }
    rust.push_str("        }\n    }\n}\n");
}

fn array_of(kind: &str) -> Option<(&str, &str)> {
    let inside = kind.strip_prefix("Array<")?.strip_suffix('>')?;
    inside.split_once(", ")
}

/// Plain arrays, because the vectors of a math library may have another size or alignment than here.
fn rust_type(kind: &str) -> String {
    if let Some((element, count)) = array_of(kind) {
        let count = if count.parse::<u32>().is_ok() {
            count.to_owned()
        } else {
            format!("{} as usize", snake_case(count).to_uppercase())
        };
        return format!("[{}; {count}]", rust_type(element));
    }
    match kind {
        "Vec2" => "[f32; 2]",
        "Vec3" => "[f32; 3]",
        "Vec4" => "[f32; 4]",
        "IVec2" => "[i32; 2]",
        "UVec2" => "[u32; 2]",
        "UVec4" => "[u32; 4]",
        "Mat4" => "[[f32; 4]; 4]",
        other => other,
    }
    .to_owned()
}

fn rust_value(kind: &str, value: &str) -> String {
    let value = value.trim();
    if let Some(inside) = value.strip_prefix('{').and_then(|v| v.strip_suffix('}')) {
        if inside.trim().is_empty() {
            return "Default::default()".to_owned();
        }
        let element = match kind {
            "IVec2" => "i32",
            "UVec2" | "UVec4" => "u32",
            "Vec2" | "Vec3" | "Vec4" => "f32",
            _ => array_of(kind).unwrap().0,
        };
        let elements = inside.split(',').map(str::trim).filter(|e| !e.is_empty());
        let elements: Vec<_> = elements.map(|e| rust_value(element, e)).collect();
        return format!("[{}]", elements.join(", "));
    }
    match kind {
        "Mat4" => "crate::gpu_types::IDENTITY".to_owned(),
        "f32" | "u32" | "i32" if value.starts_with(|c: char| c == '-' || c.is_ascii_digit()) => {
            let without_suffix = |number: &str| match number.strip_prefix("0x") {
                Some(digits) => format!("0x{}", digits.trim_end_matches('u')),
                None => number.trim_end_matches(['u', 'f']).to_owned(),
            };
            let numbers = value.split(" / ").map(without_suffix);
            numbers.collect::<Vec<_>>().join(" / ")
        }
        "f32" | "u32" | "i32" => snake_case(value).to_uppercase(),
        _ => value.to_owned(),
    }
}

/// `Gt7PaperWhiteNits` is `gt7_paper_white_nits`.
fn snake_case(name: &str) -> String {
    let mut snake = String::new();
    let letters: Vec<char> = name.chars().collect();
    for (index, &letter) in letters.iter().enumerate() {
        let after_lower = index > 0 && !letters[index - 1].is_ascii_uppercase();
        let before_lower = letters.get(index + 1).is_some_and(char::is_ascii_lowercase);
        if letter.is_ascii_uppercase() && index > 0 && (after_lower || before_lower) {
            snake.push('_');
        }
        snake.push(letter.to_ascii_lowercase());
    }
    snake
}
