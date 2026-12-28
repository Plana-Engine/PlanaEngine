//! Makes Rust structs of the ones that `GpuTypes.slang` gives the shaders, with the same defaults.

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
    while !rest.is_empty() {
        let line = rest.lines().next().unwrap_or("");
        let body = || {
            let start = rest.find('{').unwrap() + 1;
            &rest[start..rest.find("\n}").unwrap()]
        };
        if let Some(constant) = line.strip_prefix("static const ") {
            write_constant(constant, rust);
        } else if let Some(head) = line.strip_prefix("enum class ") {
            write_enum(head.split(' ').next().unwrap(), body(), rust);
        } else if let Some(name) = line
            .strip_suffix(" {")
            .and_then(|l| l.strip_prefix("struct "))
        {
            write_struct(name, body(), rust);
        }
        rest = rest.get(line.len() + 1..).unwrap_or("");
    }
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

fn write_struct(name: &str, body: &str, rust: &mut String) {
    let fields: Vec<(String, String, String)> = body
        .split(';')
        .map(str::trim)
        .filter(|field| !field.is_empty())
        .map(|field| {
            let (declaration, value) = field.split_once(" = ").unwrap_or((field, "{}"));
            let (kind, field) = declaration.rsplit_once(' ').unwrap();
            (snake_case(field), rust_type(kind), rust_value(kind, value))
        })
        .collect();
    writeln!(
        rust,
        "#[derive(Clone, Copy, Debug, PartialEq, bytemuck::NoUninit)]\n#[repr(C)]\npub struct {name} {{"
    )
    .unwrap();
    for (field, kind, _) in &fields {
        writeln!(rust, "    pub {field}: {kind},").unwrap();
    }
    writeln!(
        rust,
        "}}\nimpl Default for {name} {{\n    fn default() -> Self {{\n        Self {{"
    )
    .unwrap();
    for (field, _, value) in &fields {
        writeln!(rust, "            {field}: {value},").unwrap();
    }
    rust.push_str("        }\n    }\n}\n");
}

fn array_of(kind: &str) -> Option<(&str, &str)> {
    let inside = kind.strip_prefix("Array<")?.strip_suffix('>')?;
    inside.split_once(", ")
}

/// Plain arrays, because the vectors of a math library may ask for more alignment than the shaders give them.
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
