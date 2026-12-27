//! The agent's messages as text for a person.

use plana_core::json::Json;

fn text<'a>(object: &'a Json, key: &str) -> &'a str {
    object.str_or(key, "")
}

fn shown(value: &Json) -> String {
    value
        .as_str()
        .map_or_else(|| value.to_compact_text(), str::to_owned)
}

pub(super) fn tool_title(tool_call: &Json) -> String {
    let title = text(tool_call, "title");
    if let Some(command) = title.strip_prefix("mcp__plana__") {
        format!("engine: {command}")
    } else if let Some(tool) = title.strip_prefix("mcp__") {
        tool.replacen("__", ": ", 1)
    } else if title.is_empty() {
        "tool".to_owned()
    } else {
        title.to_owned()
    }
}

pub(super) fn content_text(block: &Json) -> String {
    match text(block, "type") {
        "" => String::new(),
        "text" => text(block, "text").to_owned(),
        kind @ ("resource_link" | "resource") => match text(block, "uri") {
            "" => format!("[{kind}]"),
            uri => format!("[{uri}]"),
        },
        kind => format!("[{kind}]"),
    }
}

pub(super) fn tool_input(tool_call: &Json) -> String {
    let input = tool_call.get("rawInput");
    if input.is_null() {
        return String::new();
    }
    let mut main = ["command", "file_path", "path"].map(|key| text(input, key));
    main.sort_by_key(|value| value.is_empty());
    if main[0].is_empty() {
        input.to_compact_text()
    } else {
        main[0].to_owned()
    }
}

pub(super) fn tool_output(update: &Json) -> String {
    let parts = update.get("content").elements().iter();
    let parts = parts.map(|item| match text(item, "type") {
        "" => String::new(),
        "content" => content_text(item.get("content")),
        "diff" => format!("edited {}", text(item, "path")),
        kind => format!("[{kind}]"),
    });
    let output = join_lines(parts);
    let raw = update.get("rawOutput");
    if output.is_empty() && !raw.is_null() {
        shown(raw)
    } else {
        output
    }
}

/// All that a tool call would do: the changed lines of its files, or else its whole input.
pub(super) fn describe_tool_call(tool_call: &Json) -> String {
    let content = tool_call.get("content").elements();
    let is_diff = |item: &Json| text(item, "type") == "diff";
    let mut parts: Vec<String> = content
        .iter()
        .map(|item| {
            if is_diff(item) {
                describe_diff(item)
            } else {
                content_text(item.get("content"))
            }
        })
        .collect();
    if !content.iter().any(is_diff) {
        let input = tool_call.get("rawInput");
        let main = tool_input(tool_call);
        // Without a main value it is the whole input already.
        let is_whole = main.starts_with('{');
        let rest = input.members().iter().filter_map(|(name, value)| {
            let value = shown(value);
            (!is_whole && value != main).then(|| format!("{name}: {value}"))
        });
        let rest: Vec<_> = rest.collect();
        parts.push(main);
        parts.extend(rest);
    }
    join_lines(parts)
}

fn join_lines(parts: impl IntoIterator<Item = String>) -> String {
    let parts: Vec<String> = parts.into_iter().filter(|part| !part.is_empty()).collect();
    parts.join("\n")
}

/// The lines that differ, with "- " and "+ " before them; the equal ones at both ends are left out.
fn describe_diff(change: &Json) -> String {
    let lines = |key| -> Vec<&str> { text(change, key).split_terminator('\n').collect() };
    let (old, new) = (lines("oldText"), lines("newText"));
    let same = |pairs: &mut dyn Iterator<Item = (&&str, &&str)>| {
        pairs.take_while(|(old, new)| old == new).count()
    };
    let first = same(&mut old.iter().zip(&new));
    let (old, new) = (&old[first..], &new[first..]);
    let last = same(&mut old.iter().rev().zip(new.iter().rev()));
    let mut diff = text(change, "path").to_owned();
    for (mark, lines) in [('-', old), ('+', new)] {
        for line in &lines[..lines.len() - last] {
            diff += &format!("\n{mark} {line}");
        }
    }
    diff
}

/// The name of a permission's option may be missing, its kind not.
pub(super) fn permission_option_name(option: &Json) -> &str {
    match (text(option, "name"), text(option, "kind")) {
        ("", "allow_once") => "Allow",
        ("", "allow_always") => "Always allow",
        ("", "reject_always") => "Always deny",
        ("", _) => "Deny",
        (name, _) => name,
    }
}

/// The message is often only "Internal error"; the agents of the official SDK say why in the details.
pub(super) fn describe_error(error: &Json) -> String {
    let message = text(error, "message");
    match text(error.get("data"), "details") {
        "" => message.to_owned(),
        details => format!("{message}: {details}"),
    }
}
