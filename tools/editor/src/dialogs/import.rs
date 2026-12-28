//! Files dropped on the window or picked with File > Import, and the dialog that asks about them one at a time.

use std::collections::{BTreeMap, BTreeSet, VecDeque};
use std::path::{Path, PathBuf};

use plana_agent::asset_import::{
    AssetImport, ImportKind, default_target, explain_refused, imported_asset_key,
    list_gltf_companions,
};
use plana_core::error::Result;
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::string_id::StringId;
use plana_platform::disk::{normalize, path_text};
use plana_platform::platform::FileAsker;

use super::{Dialog, DialogState, EditorDialog, Next};
use crate::content_kind::find_content_kind;
use crate::context::EditorContext;
use crate::panels::Panels;

/// Under the folder of its kind, without a name of its own.
const UNNAMED: &str = "/imported";

#[derive(Default)]
pub struct FileImports {
    waiting: VecDeque<PathBuf>,
    /// The person takes the files behind the first one as they are. Only one that needs an answer is asked about.
    takes_all: bool,
    /// Where the last file of a kind went; the next one is offered the same place.
    folders: BTreeMap<&'static str, String>,
}

impl FileImports {
    /// Files that come with a waiting .gltf are left out.
    fn add(&mut self, files: impl IntoIterator<Item = PathBuf>) {
        self.waiting.extend(files);
        let mut companions = BTreeSet::new();
        for file in &self.waiting {
            let is_gltf = file
                .extension()
                .is_some_and(|extension| extension.eq_ignore_ascii_case("gltf"));
            if !is_gltf {
                continue;
            }
            // The dialog of the .gltf itself tells what is wrong with it.
            let named = list_gltf_companions(file).unwrap_or_default();
            companions.extend(
                named
                    .iter()
                    .map(|name| normalize(&file.with_file_name(name))),
            );
        }
        self.waiting
            .retain(|file| !companions.contains(&normalize(file)));
    }
    fn drop_first(&mut self) {
        self.waiting.pop_front();
        self.takes_all &= !self.waiting.is_empty();
    }
}

fn folder_of(target: &str) -> &str {
    target.rfind('/').map_or("", |slash| &target[..=slash])
}

/// A bare name goes into the folder of the file's kind.
fn complete_target(typed: &str, source: &Path, kind: ImportKind) -> String {
    let typed = typed.trim();
    if typed.contains("://") {
        typed.to_owned()
    } else if typed.contains('/') {
        format!("game://{typed}")
    } else {
        format!("{}{typed}", folder_of(&default_target(source, kind)))
    }
}

fn is_in_game(cx: &EditorContext, source: &Path) -> bool {
    let path = cx.runtime().files().find_content_path(source);
    path.is_some_and(|path| path.starts_with("game://"))
}
fn has_game(cx: &EditorContext) -> bool {
    let files = cx.runtime().files();
    files.resolve_mounted_write_path("game://models").is_some()
}

fn offer_target(cx: &EditorContext, source: &Path, kind: ImportKind) -> String {
    let usual = default_target(source, kind);
    let folder = cx.imports.folders.get(kind.name());
    let folder = folder.map_or(folder_of(&usual), String::as_str);
    let wanted = format!("{folder}{}", &usual[folder_of(&usual).len()..]);
    if !wanted.ends_with(UNNAMED) {
        return wanted;
    }
    // A name without Latin letters says nothing about the file, so it never means to replace one.
    let mut free = wanted.clone();
    for number in 2.. {
        if !cx
            .runtime()
            .files()
            .exists(&imported_asset_key(source, &free))
        {
            break;
        }
        free = format!("{wanted}_{number}");
    }
    free
}

/// The dialog about the first waiting file.
#[derive(Default)]
struct ImportFile {
    running: Option<AssetImport>,
}

impl ImportFile {
    /// The file, when it can be imported.
    fn find_source(&self, cx: &EditorContext) -> Option<(PathBuf, ImportKind)> {
        let source = cx.imports.waiting.front()?;
        let kind = ImportKind::of_file(source)?;
        (self.running.is_none() && has_game(cx)).then(|| (source.clone(), kind))
    }

    fn start_import(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Result<()> {
        let Some((source, kind)) = self.find_source(cx) else {
            return Ok(());
        };
        state.error = None;
        state.text = complete_target(&state.text, &source, kind);
        cx.imports.takes_all = cx.imports.waiting.len() > 1;
        // The dialog said so when a file of that name is there.
        let replaces = replaces_file(cx, &source, &state.text);
        let target = Some(state.text.as_str());
        self.running = Some(AssetImport::start(cx.runtime(), &source, target, replaces)?);
        if !is_in_game(cx, &source) {
            let folder = folder_of(&state.text).to_owned();
            cx.imports.folders.insert(kind.name(), folder);
        }
        Ok(())
    }
}

fn replaces_file(cx: &EditorContext, source: &Path, target: &str) -> bool {
    let key = imported_asset_key(source, target);
    !is_in_game(cx, source) && cx.runtime().files().exists(&key)
}

fn say_imported(cx: &mut EditorContext, imported: &Json) {
    let asset = ("path", imported["Asset"].clone());
    let prefab = imported["Prefab"].clone();
    if prefab.is_null() {
        cx.say_with("editor.status.imported", [asset]);
    } else {
        cx.say_with("editor.status.imported_prefab", [asset, ("prefab", prefab)]);
    }
}

impl Dialog for ImportFile {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        let Some((source, kind)) = self.find_source(cx) else {
            return;
        };
        state.text = offer_target(cx, &source, kind);
        if cx.imports.takes_all && !replaces_file(cx, &source, &state.text) {
            self.confirm(cx, state);
        }
    }

    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        let Some(source) = cx.imports.waiting.front() else {
            return;
        };
        let count = cx.imports.waiting.len();
        let is_running = self.running.is_some();
        view.hint = StringId::new("editor.dialog.import_hint");
        view.title = cx.text("editor.dialog.import_asset");
        view.show_confirm = self.find_source(cx).is_some() || is_running;
        view.confirm_disabled = state.text.trim().is_empty() || is_running;
        view.confirm = cx.text(if count > 1 {
            "editor.dialog.import_all"
        } else {
            "editor.dialog.import"
        });
        view.add_line(path_text(Path::new(source.file_name().unwrap_or_default())));
        match ImportKind::of_file(source) {
            None => {
                let extension = source.extension().unwrap_or_default().to_string_lossy();
                let extension = if extension.is_empty() {
                    String::new()
                } else {
                    format!(".{extension}")
                };
                view.add_styled_line(explain_refused(&extension), "editor_error");
            }
            Some(_) if !has_game(cx) => {
                view.add_styled_line(cx.text("editor.dialog.import_needs_game"), "editor_error");
            }
            Some(_) if is_in_game(cx, source) => {
                view.add_line(cx.text("editor.dialog.import_in_game"));
            }
            Some(kind) => {
                let values = [
                    ("kind", kind.name().into()),
                    ("path", "game://<folder>/<name>".into()),
                ];
                view.add_line(cx.text_with("editor.dialog.import_to", values));
                view.show_field = true;
                if kind == ImportKind::Model {
                    let folder = [("folder", "game://prefabs/".into())];
                    let note = cx.text_with("editor.dialog.import_prefab_note", folder);
                    view.add_styled_line(note, "editor_muted");
                }
                let target = complete_target(&state.text, source, kind);
                if !is_running && replaces_file(cx, source, &target) {
                    let question = cx.text("editor.dialog.import_replaces");
                    view.add_styled_line(question, "editor_question");
                    view.confirm = cx.text("editor.dialog.replace");
                }
            }
        }
        if is_running {
            view.add_styled_line(cx.text("editor.dialog.importing"), "editor_question");
        }
        if count > 1 {
            let more = [("count", (count - 1).into())];
            let more = cx.text_with("editor.dialog.import_more", more);
            view.add_styled_line(more, "editor_muted");
            view.show_discard = true;
            view.discard = StringId::new("editor.dialog.import_skip");
            view.cancel = StringId::new("editor.dialog.import_cancel_all");
        }
    }

    /// Goes on with the files behind it too, asking only where one needs an answer.
    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        if let Err(error) = self.start_import(cx, state) {
            state.error = Some(error.message);
        }
        Next::Stay
    }
    fn update(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let running = self.running.as_mut();
        let Some(done) = running.and_then(|running| running.try_finish(cx.runtime_mut())) else {
            return Next::Stay;
        };
        self.running = None;
        match done {
            Ok(imported) => {
                say_imported(cx, &imported);
                cx.imports.drop_first();
                Next::Close
            }
            Err(error) => state.fail(error.message),
        }
    }
    fn discard(&mut self, cx: &mut EditorContext) {
        cx.imports.drop_first();
    }
    /// What the import that runs copied goes away again.
    fn cancel(&mut self, cx: &mut EditorContext) {
        cx.imports.waiting.clear();
        cx.imports.takes_all = false;
    }
}

pub(crate) fn pick_files_to_import(cx: &mut EditorContext) {
    let filter = cx.text("editor.dialog.import_files");
    let extensions = ImportKind::ALL.iter().flat_map(|kind| kind.extensions());
    let extensions: Vec<_> = extensions
        .map(|extension| extension.trim_start_matches('.'))
        .collect();
    let window = cx.runtime_mut().platform();
    if !window.show_open_file_dialog(FileAsker::Import, &filter, &extensions.join(";")) {
        cx.say("editor.status.import_needs_window");
    }
}

fn list_files_to_import(folder: &Path) -> Vec<PathBuf> {
    let entries = std::fs::read_dir(folder).into_iter().flatten().flatten();
    let mut files: Vec<_> = entries
        .map(|entry| entry.path())
        .filter(|file| ImportKind::of_file(file).is_some())
        .collect();
    files.sort();
    files
}

/// A file of the open content opens, and a folder gives what is in it. Returns whether that is all there is to do.
fn open_offered_file(cx: &mut EditorContext, file: &Path) -> bool {
    if file.is_dir() {
        let inside = list_files_to_import(file);
        if inside.is_empty() {
            let path = [("path", path_text(file).into())];
            cx.show_error(cx.text_with("editor.status.nothing_to_import", path));
        }
        cx.imports.add(inside);
        return true;
    }
    let path = cx.runtime().files().find_content_path(file);
    let path = path.filter(|path| find_content_kind(path).is_some_and(|kind| kind.opens));
    if let Some(path) = &path {
        cx.open_file(path);
    }
    path.is_some()
}

/// Takes what was dropped or picked since the last frame, and asks about the first file while no other dialog is open.
pub(crate) fn take_offered_files(cx: &mut EditorContext, panels: &Panels) {
    let window = cx.runtime_mut().platform();
    let mut files = window.take_picked_files(FileAsker::Import);
    files.append(&mut window.take_opened_files());
    if let Some(reason) = window.take_open_file_dialog_error() {
        let reason = [("reason", reason.into())];
        cx.show_error(cx.text_with("editor.status.file_dialog_failed", reason));
    }
    if !files.is_empty() {
        cx.imports.add(files.into_iter().map(PathBuf::from));
    }
    if panels.dialog.is_open() {
        return;
    }
    let Some(first) = cx.imports.waiting.front().cloned() else {
        return;
    };
    if open_offered_file(cx, &first) {
        cx.imports.drop_first();
    } else {
        cx.open_dialog(ImportFile::default());
    }
}
