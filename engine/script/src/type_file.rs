//! Writes what a script can use as Luau types, for luau-lsp and for people who look up a name.

use std::collections::BTreeSet;
use std::fmt::Write as _;

use plana_core::reflect::{FieldInfo, FieldKind, TypeInfo};

use crate::engine_types::{EngineTypes, TypeKind};

const MOST_ASKED: usize = 6;

/// A query that asks for one to six components.
fn write_queries(text: &mut String) {
    let mut overloads = Vec::new();
    for count in 1..=MOST_ASKED {
        let names: Vec<_> = ('A'..).take(count).map(String::from).collect();
        let generics = names.join(", ");
        let own = format!("Query{count}<{generics}>");
        let optionals: Vec<_> = names.iter().map(|name| format!("{name}?")).collect();
        let _ = writeln!(
            text,
            "export type {own} = {{\n\t--- for entity, ... in query:each() do\n\teach: (self: {own}) -> (() -> (Entity, \
             {generics})),\n\t--- nil when the entity is gone or lacks one of the components\n\tget: (self: {own}, \
             entity: Entity?) -> ({}),\n\tcount: (self: {own}) -> number,\n\twith: (self: {own}, component: \
             AnyComponent) -> {own},\n\twithout: (self: {own}, component: AnyComponent) -> {own},\n}}",
            optionals.join(", ")
        );
        let asked: Vec<_> = names
            .iter()
            .map(|name| format!("{}: Component<{name}>", name.to_lowercase()))
            .collect();
        overloads.push(format!(
            "(<{generics}>(self: System, {}) -> {own})",
            asked.join(", ")
        ));
    }
    let _ = writeln!(
        text,
        "export type QueryFunction =\n\t{}",
        overloads.join("\n\t& ")
    );
}

fn type_of_kind(kind: FieldKind) -> &'static str {
    match kind {
        FieldKind::Bool => "boolean",
        FieldKind::I32
        | FieldKind::U32
        | FieldKind::I64
        | FieldKind::U64
        | FieldKind::F32
        | FieldKind::F64 => "number",
        FieldKind::String | FieldKind::Enum => "string",
        FieldKind::Vec2 | FieldKind::Vec3 | FieldKind::Quat => "vector",
        FieldKind::Vec4 => "{ number }",
        FieldKind::WorldPosition => "WorldPosition",
        FieldKind::EntityRef => "Entity?",
        FieldKind::StringId => "string?",
        FieldKind::Array => "{ any }",
        FieldKind::Object => "any",
    }
}

fn type_of_field(field: &FieldInfo) -> String {
    let element = (field.element_type)();
    let mut text = match field.kind {
        FieldKind::Enum if !field.enum_names.is_empty() => {
            let names: Vec<_> = (field.enum_names.iter())
                .map(|name| format!("\"{name}\""))
                .collect();
            names.join(" | ")
        }
        FieldKind::Array => match element {
            Some(info) => format!("{{ {}Fields }}", info.name),
            None => format!("{{ {} }}", type_of_kind(field.element_kind)),
        },
        FieldKind::Object => {
            element.map_or("any".to_owned(), |info| format!("{}Fields", info.name))
        }
        kind => type_of_kind(kind).to_owned(),
    };
    let is_optional = field.value_when_set.is_some() && !text.ends_with('?') && text != "any";
    if is_optional {
        text = format!("({text})?");
    }
    text
}

fn write_fields(text: &mut String, info: &TypeInfo, takes_part: bool) {
    let _ = writeln!(text, "export type {}Fields = {{", info.name);
    for field in &info.fields {
        for line in field.description.lines() {
            let _ = writeln!(text, "\t--- {line}");
        }
        let mut of = type_of_field(field);
        if takes_part && !field.flags.required && !of.ends_with('?') && of != "any" {
            of = format!("({of})?");
        }
        let is_name = !field.key.contains('.');
        let _ = if is_name {
            writeln!(text, "\t{}: {of},", field.key)
        } else {
            writeln!(text, "\t[\"{}\"]: {of},", field.key)
        };
    }
    text.push_str("}\n");
}

/// The types that fields of `info` hold, and theirs.
fn collect_held(info: &'static TypeInfo, held: &mut Vec<&'static TypeInfo>) {
    for field in &info.fields {
        if let Some(of) = (field.element_type)()
            && !held.iter().any(|known| known.name == of.name)
        {
            held.push(of);
            collect_held(of, held);
        }
    }
}

pub fn write_type_file(engine: &EngineTypes) -> String {
    let mut text = String::from(include_str!("types_head.d.luau"));
    write_queries(&mut text);
    text.push_str(include_str!("types_system.d.luau"));

    let mut written = BTreeSet::new();
    for &(kind, info) in &engine.types {
        for line in info.description.lines() {
            let _ = writeln!(text, "--- {line}");
        }
        let takes_part = kind == TypeKind::Request;
        write_fields(&mut text, info, takes_part);
        written.insert(info.name);
    }
    let mut held = Vec::new();
    for &(_, info) in &engine.types {
        collect_held(info, &mut held);
    }
    for info in held {
        if written.insert(info.name) {
            write_fields(&mut text, info, false);
        }
    }

    text.push_str(include_str!("types_plana.d.luau"));
    for &(kind, info) in &engine.types {
        let of = match kind {
            TypeKind::Component | TypeKind::EngineState => "Component",
            TypeKind::Resource => "Resource",
            TypeKind::Tuning => "Tuning",
            TypeKind::Request => "Request",
            TypeKind::Message => "Message",
        };
        let _ = writeln!(text, "\t{name}: {of}<{name}Fields>,", name = info.name);
    }
    text.push_str("}\n");
    text
}
