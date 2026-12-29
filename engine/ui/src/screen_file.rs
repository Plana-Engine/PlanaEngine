//! Reads and checks a `.ui.json` screen with the list templates that it uses.

use std::collections::{BTreeMap, BTreeSet};
use std::rc::Rc;

use plana_core::bail;
use plana_core::error::{Result, ResultContext as _};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::names::describe_unknown_name;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue as _, Reflect};
use plana_core::string_id::StringId;
use plana_core::ui_control::UiActionPart;
use plana_core::uuid::Uuid;
use plana_world::components::ChildOf;
use plana_world::scene::resolve_file_names;
use plana_world::world::{MAX_PARENT_DEPTH, World};

use crate::bind::{Bindable, ItemKind, check_entity_bindings};
use crate::binding::{UiBindSource, UiBindTarget, UiBinding};
use crate::components::{
    Button, Checkbox, DropTarget, Dropdown, ImageNode, Menu, Node, Panel, Popup, ScrollPosition,
    Slider, Splitter, TabPage, Tabs, Text, TextInput, TextLayout, Tooltip, UiAction, UiBind,
    UiList, UiTree, VideoNode,
};
use crate::list::{ListTemplates, find_list_item_kind, find_template_row_height};
use crate::localization::find_text_args;
use crate::resources::{UiInputMode, UiStrings};
use crate::style::UiStyles;
use crate::ui_world::UiPurpose;

/// Where the screens of the Editor are.
pub const EDITOR_SCREEN_FOLDER: &str = "engine://editor/ui/";

const PREVIEW_ITEM: &str = "preview_item";
const INPUT_MODE: &str = "input_mode";
const CANCEL_ACTION: &str = "cancel_action";

pub(crate) struct ScreenFile {
    pub path: String,
    /// The entities, as a scene file has them.
    pub scene: Json,
    pub input_mode: UiInputMode,
    pub cancel_action: Option<StringId>,
    pub preview_item: Option<Rc<Json>>,
    pub templates: ListTemplates,
}

/// By name, what each takes from its control.
pub(crate) type KnownActions = BTreeMap<StringId, Option<&'static [UiActionPart]>>;

/// What a screen file is checked against.
pub(crate) struct ScreenRules<'a> {
    pub purpose: UiPurpose,
    pub files: &'a dyn Files,
    pub ui: &'a World,
    pub game: Option<&'a World>,
    pub components: &'a BTreeSet<&'static str>,
    pub styles: &'a UiStyles,
    pub actions: &'a KnownActions,
}
impl<'a> ScreenRules<'a> {
    fn bindable(&self) -> Bindable<'a> {
        Bindable {
            game: self.game,
            purpose: self.purpose,
        }
    }
}

fn entities(file: &Json) -> &[Json] {
    file["entities"].elements()
}
fn fields_of<T: Reflect>(entity: &Json) -> &Json {
    &entity["components"][T::NAME]
}
fn has<T: Reflect>(entity: &Json) -> bool {
    entity["components"].contains(T::NAME)
}
fn uuid_of(entity: &Json) -> &str {
    entity.str_or("uuid", "")
}
fn parent_uuid_of(entity: &Json) -> &str {
    fields_of::<ChildOf>(entity).str_or("parent", "")
}
fn name_of(entity: &Json) -> &str {
    match entity.str_or("name", "") {
        "" => uuid_of(entity),
        name => name,
    }
}

/// The entities of one file by UUID and by parent.
struct EntityTree<'a> {
    by_uuid: BTreeMap<&'a str, &'a Json>,
    children_of: BTreeMap<&'a str, Vec<&'a Json>>,
}

impl<'a> EntityTree<'a> {
    fn new(file: &'a Json) -> Self {
        let mut children_of: BTreeMap<_, Vec<_>> = BTreeMap::new();
        for entity in entities(file)
            .iter()
            .filter(|entity| has::<ChildOf>(entity))
        {
            let siblings = children_of.entry(parent_uuid_of(entity)).or_default();
            siblings.push(entity);
        }
        let by_uuid = entities(file)
            .iter()
            .map(|entity| (uuid_of(entity), entity));
        Self {
            by_uuid: by_uuid.collect(),
            children_of,
        }
    }
    fn parent(&self, entity: &Json) -> Option<&'a Json> {
        self.by_uuid.get(parent_uuid_of(entity)).copied()
    }
    fn parent_has<T: Reflect>(&self, entity: &Json) -> bool {
        self.parent(entity).is_some_and(has::<T>)
    }
    fn children_with<T: Reflect>(&self, entity: &Json) -> Vec<&'a Json> {
        let children = self.children_of.get(uuid_of(entity));
        let with = children.into_iter().flatten().copied();
        with.filter(|child| has::<T>(child)).collect()
    }

    fn check_parents(&self, entity: &'a Json) -> Result<()> {
        let mut at = entity;
        let mut depth = 0;
        while has::<ChildOf>(at) {
            match self.parent(at) {
                Some(parent) if depth < MAX_PARENT_DEPTH => at = parent,
                _ => bail!(
                    "a 'ChildOf' parent is another entity of the same screen, with no cycle and at most \
                     {MAX_PARENT_DEPTH} deep"
                ),
            }
            depth += 1;
        }
        Ok(())
    }

    fn check_places(&self, entity: &Json) -> Result<()> {
        if has::<Popup>(entity)
            && !self.parent_has::<Dropdown>(entity)
            && !self.parent_has::<Menu>(entity)
        {
            bail!("a 'Popup' is the child of a 'Dropdown' or 'Menu'");
        }
        if has::<Tooltip>(entity) && !self.parent_has::<Button>(entity) {
            bail!("a 'Tooltip' is the child of a 'Button'");
        }
        if has::<TabPage>(entity) && !self.parent_has::<Tabs>(entity) {
            bail!("a 'TabPage' is the child of a 'Tabs'");
        }
        if has::<Dropdown>(entity) || has::<Menu>(entity) {
            let count = self.children_with::<Popup>(entity).len();
            if count != 1 {
                bail!(
                    "'Dropdown' or 'Menu' {} has {count} 'Popup' children; it needs one",
                    name_of(entity)
                );
            }
        }
        Ok(())
    }

    fn check_splitter(&self, entity: &Json) -> Result<()> {
        if !has::<Splitter>(entity) {
            return Ok(());
        }
        let target = fields_of::<Splitter>(entity).str_or("target", "");
        let is_sibling = target != uuid_of(entity)
            && self
                .by_uuid
                .get(target)
                .is_some_and(|target| parent_uuid_of(target) == parent_uuid_of(entity));
        if !is_sibling {
            bail!(
                "'Splitter' '{}' resizes a sibling Node: its target names another Node with the same parent",
                name_of(entity)
            );
        }
        Ok(())
    }

    fn check_text_input(&self, entity: &Json) -> Result<()> {
        if !has::<TextInput>(entity) {
            return Ok(());
        }
        let is_one_line = fields_of::<TextInput>(entity)["multi_line"].as_bool() != Some(true);
        if is_one_line && fields_of::<Node>(entity).str_or("overflow_x", "") != "Scroll" {
            bail!(
                r#"a one-line 'TextInput' scrolls sideways to its caret: its Node has "overflow_x": "Scroll""#
            );
        }
        let texts = self.children_with::<Text>(entity);
        let [text] = texts[..] else {
            bail!(
                "'TextInput' {} has {} Text children; it needs one (its key is the placeholder)",
                name_of(entity),
                texts.len()
            );
        };
        if !is_one_line {
            return Ok(());
        }
        if fields_of::<TextLayout>(text).str_or("line_break", "") != "NoWrap" {
            bail!(
                r#"a one-line 'TextInput''s Text is one line: "TextLayout": {{"line_break": "NoWrap"}}"#
            );
        }
        if fields_of::<Node>(text)["flex_shrink_factor"].as_f64() != Some(0.0) {
            bail!(
                r#"a one-line 'TextInput''s Text keeps its whole line wide so the field can scroll: its Node has "flex_shrink_factor": 0"#
            );
        }
        Ok(())
    }
}

fn check_entity_ids(file: &Json) -> Result<()> {
    let mut seen = BTreeSet::new();
    for entity in entities(file) {
        if !entity.is_object() {
            bail!("entity entry must be a JSON object");
        }
        if !entity.contains("uuid") {
            bail!(
                r#"entity '{}' has no uuid: an entity without "Uuid" needs a name no other entity of the file has"#,
                entity.str_or("name", "")
            );
        }
        let Some(uuid) = Uuid::parse(uuid_of(entity)) else {
            bail!("entity 'uuid' is invalid");
        };
        if !seen.insert(uuid) {
            bail!("duplicate entity uuid '{uuid}'");
        }
    }
    Ok(())
}

/// Every entity gets its UUID, and what they are to each other is checked.
fn resolve_entities(rules: &ScreenRules, file: &mut Json, path: &str) -> Result<()> {
    if !file["entities"].is_array() {
        bail!("a screen file needs an 'entities' array");
    }
    resolve_file_names(rules.ui, file, &format!("{path}#"))?;
    check_entity_ids(file)?;
    let tree = EntityTree::new(file);
    for entity in entities(file) {
        (rules.ui)
            .check_components_json(None, &entity["components"], FieldFilter::All)
            .context(format!("'{}'", name_of(entity)))?;
        tree.check_parents(entity)?;
        tree.check_places(entity)?;
        tree.check_splitter(entity)?;
        tree.check_text_input(entity)?;
    }
    Ok(())
}

fn check_content(rules: &ScreenRules, file: &Json) -> Result<()> {
    if !file.is_object() {
        bail!("a screen file is one JSON object");
    }
    if file.str_or("screen", "").is_empty() {
        bail!(r#"a screen file names its screen: "screen": "pause_menu""#);
    }
    for of_scene in ["scene_name", "required_game_module"] {
        if file.contains(of_scene) {
            bail!("'{of_scene}' belongs to scenes, not screens");
        }
    }
    for entity in entities(file) {
        for component in entity["components"].members().keys() {
            if !rules.components.contains(component.as_str()) {
                bail!("'{component}' is not a UI component: a screen holds only UI components");
            }
        }
    }
    check_screen_styles(file, rules.styles)
}

/// Whether a control of the entity, which is in a row of a list or not, gives the action this part.
fn gives_part(entity: &Json, is_drop: bool, is_in_row: bool, part: UiActionPart) -> bool {
    match part {
        UiActionPart::Checked => has::<Checkbox>(entity) && !is_drop,
        UiActionPart::Slider => has::<Slider>(entity) && !is_drop,
        UiActionPart::Option => has::<Dropdown>(entity) && !is_drop,
        UiActionPart::Text => has::<TextInput>(entity) || is_drop,
        UiActionPart::TextEdit => has::<TextInput>(entity) && !is_drop,
        UiActionPart::Row => is_in_row,
    }
}

fn check_actions(file: &Json, actions: &KnownActions, is_in_row: bool) -> Result<()> {
    for entity in entities(file) {
        let pressed = fields_of::<UiAction>(entity).str_or("name", "");
        let dropped = fields_of::<DropTarget>(entity).str_or("action", "");
        let finished = fields_of::<VideoNode>(entity).str_or("finished_action", "");
        if has::<UiAction>(entity) && pressed.is_empty() {
            bail!(r#"'UiAction' names its action: "name": "memo.close""#);
        }
        if has::<DropTarget>(entity) && dropped.is_empty() {
            bail!(r#"'DropTarget' names its action: "action": "editor.drop""#);
        }
        for (name, is_drop) in [(pressed, false), (dropped, true), (finished, false)] {
            if name.is_empty() {
                continue;
            }
            let Some(takes) = actions.get(&StringId::new(name)) else {
                bail!(
                    "UI action '{name}' is not an action the game handles: the game registers it"
                );
            };
            let mut takes = takes.unwrap_or_default().iter();
            if let Some(part) = takes.find(|part| !gives_part(entity, is_drop, is_in_row, **part)) {
                bail!(
                    "UI action '{name}' takes a {part:?}, which '{}' does not give",
                    name_of(entity)
                );
            }
        }
    }
    Ok(())
}

fn check_purpose(purpose: UiPurpose, path: &str, what: &str) -> Result<()> {
    match (purpose, path.starts_with(EDITOR_SCREEN_FOLDER)) {
        (UiPurpose::Runtime, true) => {
            bail!("{what} '{path}' is for Editor UI ({EDITOR_SCREEN_FOLDER}...), not runtime UI")
        }
        (UiPurpose::Editor, false) => {
            bail!("{what} '{path}' is for runtime UI; Editor UI lives under {EDITOR_SCREEN_FOLDER}")
        }
        _ => Ok(()),
    }
}

fn read_preview_kind(item: &Json) -> Result<ItemKind> {
    let kind = match item {
        Json::Object(_) => FieldKind::Object,
        Json::Bool(_) => FieldKind::Bool,
        Json::String(_) => FieldKind::String,
        _ if item.is_number() => FieldKind::F64,
        _ => {
            bail!("preview_item is an object, string, number or boolean, like one item of the list")
        }
    };
    Ok(ItemKind { kind, fields: None })
}

fn read_input_mode(file: &Json) -> Result<UiInputMode> {
    match file.get(INPUT_MODE).map(Json::as_str) {
        None | Some(Some("game")) => Ok(UiInputMode::Game),
        Some(Some("menu")) => Ok(UiInputMode::Menu),
        _ => bail!(r#"input_mode is "game" (the default) or "menu""#),
    }
}

fn read_cancel_action(
    file: &Json,
    input_mode: UiInputMode,
    actions: &KnownActions,
) -> Result<Option<StringId>> {
    if file[CANCEL_ACTION].is_null() {
        return Ok(None);
    }
    let action = StringId::new(file.str_or(CANCEL_ACTION, ""));
    let known = actions.get(&action);
    let (UiInputMode::Menu, Some(takes)) = (input_mode, known) else {
        bail!(
            r#"cancel_action is a UI action the game handles, and only a menu ("input_mode": "menu") has one"#
        );
    };
    if let Some(part) = takes.unwrap_or_default().first() {
        bail!("cancel_action '{action}' takes a {part:?}, which Escape does not give");
    }
    Ok(Some(action))
}

/// A list in a row lists a field of the row's item.
fn find_nested_item_kind(source: &UiBindSource, row: &ItemKind) -> Result<ItemKind> {
    if !source.is_item() || source.field.is_empty() || row.kind != FieldKind::Object {
        bail!(
            r#"a list in a list template lists a field of its row's item, such as "item.options""#
        );
    }
    let Some(fields) = row.fields else {
        return Ok(*row);
    };
    match fields.find_field(&source.field) {
        Some(field) if field.kind == FieldKind::Array => Ok(ItemKind::of_list(field)),
        _ => bail!(
            "list source '{source}' is not an array field of a {}",
            fields.name
        ),
    }
}

struct ListSettings {
    template_paths: Vec<String>,
    item: ItemKind,
    is_virtual: bool,
}

fn read_list_settings(
    rules: &ScreenRules,
    entity: &Json,
    row: Option<&ItemKind>,
) -> Result<ListSettings> {
    let list = fields_of::<UiList>(entity);
    let from = UiBindSource::from_json(&list["from"], FieldFilter::All)?;
    let item = match row {
        Some(row) => find_nested_item_kind(&from, row)?,
        None => find_list_item_kind(rules.bindable(), &from)?,
    };
    let template = list.str_or("template", "");
    if template.is_empty() {
        bail!(r#"names its item file: "template""#);
    }
    let mut template_paths = vec![template.to_owned()];
    for other in list["item_templates"].elements() {
        match other.as_str() {
            Some(path) if !path.is_empty() => template_paths.push(path.to_owned()),
            _ => bail!("item_templates are item file paths"),
        }
    }
    let is_virtual = list["virtual"].as_bool().unwrap_or(false);
    if has::<UiTree>(entity) && !is_virtual {
        bail!(r#"the list of a UiTree is virtual: "virtual": true"#);
    }
    if has::<UiTree>(entity) && item.kind != FieldKind::Object {
        bail!(r#"the items of a UiTree are objects with a whole-number "Depth""#);
    }
    let scrolls = fields_of::<Node>(entity).str_or("overflow_y", "") == "Scroll"
        && has::<ScrollPosition>(entity);
    if is_virtual && !scrolls {
        bail!(
            r#"a virtual UiList scrolls: its Node has "overflow_y": "Scroll" and it has a ScrollPosition"#
        );
    }
    Ok(ListSettings {
        template_paths,
        item,
        is_virtual,
    })
}

fn check_template(
    rules: &ScreenRules,
    template: &Json,
    item: &ItemKind,
    may_hold_lists: bool,
) -> Result<()> {
    let mut root_count = 0;
    for entity in entities(template) {
        root_count += usize::from(!has::<ChildOf>(entity));
        if !may_hold_lists && has::<UiList>(entity) {
            bail!("lists nest one level");
        }
        check_entity_bindings(&entity["components"], rules.bindable(), Some(item))?;
    }
    if root_count != 1 {
        bail!("needs exactly one root");
    }
    check_content(rules, template)
}

/// All templates of a virtual list have rows of one fixed height.
fn check_row_heights(paths: &[String], templates: &BTreeMap<String, Json>) -> Result<()> {
    let mut first = None;
    for path in paths {
        let Some(height) = find_template_row_height(&templates[path]) else {
            bail!(
                r#"template '{path}': a virtual UiList's row root has a fixed height, such as "48px""#
            );
        };
        if *first.get_or_insert(height) != height {
            bail!("template '{path}': a virtual UiList's templates have the same row height");
        }
    }
    Ok(())
}

/// Reads the templates of a list, and of the lists in them. `row` is the item of the row that the list is in.
fn read_list(
    rules: &ScreenRules,
    entity: &Json,
    row: Option<&ItemKind>,
    templates: &mut BTreeMap<String, Json>,
) -> Result<()> {
    let settings = read_list_settings(rules, entity, row).context("UiList")?;
    for path in &settings.template_paths {
        check_purpose(rules.purpose, path, "template")?;
        let template = read_template(rules, path, &settings.item, row.is_none(), templates)
            .context(format!("template '{path}'"))?;
        templates.insert(path.clone(), template);
    }
    if settings.is_virtual {
        check_row_heights(&settings.template_paths, templates)?;
    }
    Ok(())
}

fn read_template(
    rules: &ScreenRules,
    path: &str,
    item: &ItemKind,
    may_hold_lists: bool,
    templates: &mut BTreeMap<String, Json>,
) -> Result<Json> {
    let template = Json::parse(&rules.files.read(path)?).context("is not valid JSON")?;
    check_template(rules, &template, item, may_hold_lists)?;
    for entity in entities(&template)
        .iter()
        .filter(|entity| has::<UiList>(entity))
    {
        read_list(rules, entity, Some(item), templates)?;
    }
    Ok(template)
}

fn read_templates(
    rules: &ScreenRules,
    file: &Json,
    preview_item: Option<&ItemKind>,
) -> Result<ListTemplates> {
    let mut templates = BTreeMap::new();
    for entity in entities(file) {
        check_entity_bindings(&entity["components"], rules.bindable(), preview_item)?;
        if has::<UiList>(entity) {
            read_list(rules, entity, preview_item, &mut templates)?;
        }
    }
    let resolve = |(path, mut template): (String, Json)| {
        check_actions(&template, rules.actions, true)
            .and_then(|()| resolve_entities(rules, &mut template, &path))
            .context(format!("template '{path}'"))?;
        Ok((path, Rc::new(template)))
    };
    templates.into_iter().map(resolve).collect()
}

fn read_scene(rules: &ScreenRules, path: &str, file: &Json) -> Result<Json> {
    // A template that is opened alone shows its preview_item.
    check_actions(file, rules.actions, file.contains(PREVIEW_ITEM))?;
    let mut scene = file.clone();
    scene.set("scene_name", file["screen"].clone());
    for of_screen in ["screen", PREVIEW_ITEM, INPUT_MODE, CANCEL_ACTION] {
        scene.remove(of_screen);
    }
    resolve_entities(rules, &mut scene, path)?;
    Ok(scene)
}

fn read_checked_screen(rules: &ScreenRules, path: &str, file: &Json) -> Result<ScreenFile> {
    check_content(rules, file)?;
    let input_mode = read_input_mode(file)?;
    let preview = file.get(PREVIEW_ITEM);
    let preview_kind = preview.map(read_preview_kind).transpose()?;
    Ok(ScreenFile {
        path: path.to_owned(),
        input_mode,
        cancel_action: read_cancel_action(file, input_mode, rules.actions)?,
        preview_item: preview.map(|item| Rc::new(item.clone())),
        templates: read_templates(rules, file, preview_kind.as_ref())?,
        scene: read_scene(rules, path, file)?,
    })
}

pub(crate) fn read_screen_file(rules: &ScreenRules, path: &str, file: &Json) -> Result<ScreenFile> {
    check_purpose(rules.purpose, path, "screen")?;
    read_checked_screen(rules, path, file).context(format!("screen '{path}'"))
}

/// A component that names a style, with what kind of style it is.
struct Styled {
    component: &'static str,
    kind: &'static str,
    has_style: fn(&UiStyles, &StringId) -> bool,
}

static STYLED: [Styled; 6] = [
    Styled {
        component: Text::NAME,
        kind: "text",
        has_style: |styles, name| styles.texts.contains_key(name),
    },
    Styled {
        component: Panel::NAME,
        kind: "panel",
        has_style: |styles, name| styles.panels.contains_key(name),
    },
    Styled {
        component: Button::NAME,
        kind: "button",
        has_style: |styles, name| styles.buttons.contains_key(name),
    },
    Styled {
        component: Checkbox::NAME,
        kind: "checkbox",
        has_style: |styles, name| styles.checkboxes.contains_key(name),
    },
    Styled {
        component: Slider::NAME,
        kind: "slider",
        has_style: |styles, name| styles.sliders.contains_key(name),
    },
    Styled {
        component: TextInput::NAME,
        kind: "text input",
        has_style: |styles, name| styles.text_inputs.contains_key(name),
    },
];

impl Styled {
    fn check(&self, entity: &Json, is_in_button: bool, styles: &UiStyles) -> Result<()> {
        let component = self.component;
        let Some(fields) = entity["components"].get(component) else {
            return Ok(());
        };
        if component == Panel::NAME && has::<Button>(entity) {
            if fields.contains("style") {
                bail!("'Panel' on a Button takes no 'style': the Button's style names its panels");
            }
            return Ok(());
        }
        let takes_style_of_button =
            component == Text::NAME && is_in_button && !fields.contains("style");
        // An endless slider has no track or thumb to draw.
        let is_not_drawn = component == Slider::NAME && fields["endless"].as_bool() == Some(true);
        if takes_style_of_button || is_not_drawn {
            return Ok(());
        }
        let name = fields.str_or("style", "");
        let kind = self.kind;
        if name.is_empty() {
            bail!(r#"'{component}' names a {kind} style: "style": "<name>" (ui style files)"#);
        }
        if !(self.has_style)(styles, &StringId::new(name)) {
            bail!(
                "'{component}' names {kind} style '{name}', which the ui style files do not have"
            );
        }
        Ok(())
    }
}

/// By name and by UUID: a file names a parent either way.
fn find_buttons(file: &Json) -> BTreeSet<&str> {
    let buttons = entities(file).iter().filter(|entity| has::<Button>(entity));
    buttons
        .flat_map(|entity| [entity.str_or("name", ""), uuid_of(entity)])
        .filter(|name| !name.is_empty())
        .collect()
}

pub(crate) fn check_screen_styles(file: &Json, styles: &UiStyles) -> Result<()> {
    let buttons = find_buttons(file);
    for entity in entities(file) {
        let is_in_button = buttons.contains(parent_uuid_of(entity));
        for styled in &STYLED {
            styled.check(entity, is_in_button, styles)?;
        }
        let color = fields_of::<ImageNode>(entity).str_or("color", "");
        if !color.is_empty() && !styles.palette.contains_key(&StringId::new(color)) {
            bail!("'ImageNode' color '{color}' is not a palette color");
        }
        let bar = fields_of::<ScrollPosition>(entity).str_or("bar", "");
        if !bar.is_empty() && !styles.scroll_bars.contains_key(&StringId::new(bar)) {
            bail!("'ScrollPosition' bar '{bar}' is not one of scroll_bar_styles");
        }
        let slider = fields_of::<Slider>(entity);
        let min = slider["min"].as_f64().unwrap_or(0.0);
        let max = slider["max"].as_f64().unwrap_or(1.0);
        if max <= min {
            bail!("'Slider' max ({max}) must be above its min ({min})");
        }
    }
    Ok(())
}

/// What fills the {arguments} of the text, or `None` when a binding picks its key while the game runs.
fn find_given_args(entity: &Json) -> Option<BTreeSet<String>> {
    let args = fields_of::<Text>(entity)["args"].members().keys();
    let mut given: BTreeSet<_> = args.cloned().collect();
    for binding in fields_of::<UiBind>(entity)["bindings"].elements() {
        match UiBinding::from_json(binding, FieldFilter::All).map(|binding| binding.to) {
            Ok(UiBindTarget::Field(field))
                if (field.component, field.key) == (Text::NAME, "key") =>
            {
                return None;
            }
            Ok(UiBindTarget::TextArg(name)) => {
                given.insert(name);
            }
            _ => {}
        }
    }
    Some(given)
}

fn check_text(entity: &Json, strings: &UiStrings) -> Result<()> {
    let key = fields_of::<Text>(entity).str_or("key", "");
    let Some(given) = find_given_args(entity).filter(|_| !key.is_empty()) else {
        return Ok(());
    };
    let Some(string) = strings.get(&StringId::new(key)) else {
        bail!("text key '{key}' has no string in the default language");
    };
    let wanted = find_text_args(string);
    if let Some(unknown) = given.iter().find(|name| !wanted.contains(name.as_str())) {
        let known: Vec<_> = wanted.into_iter().collect();
        let problem = describe_unknown_name("argument", unknown, &known);
        bail!(r#"{problem} of text '{key}' ("{string}")"#);
    }
    if let Some(missing) = wanted.iter().find(|name| !given.contains(**name)) {
        bail!(
            r#"nothing fills {{{missing}}} of text '{key}' ("{string}"): neither args nor UiBind"#
        );
    }
    Ok(())
}

/// Every key and {argument} of the screen's texts is one of `strings`, those of the default language.
pub(crate) fn check_screen_texts(file: &Json, strings: &UiStrings) -> Result<()> {
    entities(file).iter().try_for_each(|entity| {
        check_text(entity, strings).context(format!("'{}'", name_of(entity)))
    })
}
