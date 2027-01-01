use std::rc::Rc;

use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, Reflect, read_whole};

use crate::EditorCommands;
use crate::world_editor::WorldEditor;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum CommandKind {
    /// Only reads.
    Query,
    /// Changes the scene, which can be undone.
    Edit,
    /// Drives the engine.
    Control,
}

impl CommandKind {
    fn note(self) -> &'static str {
        match self {
            Self::Query => "[query: reads only]",
            Self::Edit => "[edit: changes the scene]",
            Self::Control => "[control: drives the engine]",
        }
    }
}

type Handler = Rc<dyn Fn(&mut EditorCommands, &Json) -> Result<Json>>;

/// One thing that people, through the Editor, and agents can ask of the engine by name.
#[derive(Clone)]
pub struct EditorCommand {
    pub kind: CommandKind,
    pub name: &'static str,
    pub description: String,
    /// Agents are not told of it.
    pub for_editor_only: bool,
    pub input_schema: Json,
    validate: fn(&str, &Json) -> Result<()>,
    pub(crate) run: Handler,
}

impl EditorCommand {
    pub(crate) fn query<P: Reflect>(
        name: &'static str,
        description: &str,
        run: fn(&EditorCommands, P) -> Result<Json>,
    ) -> Self {
        Self::new(
            CommandKind::Query,
            name,
            description,
            move |commands, params| run(commands, params),
        )
    }

    /// Changes the scene.
    pub(crate) fn edit<P: Reflect>(
        name: &'static str,
        description: &str,
        run: fn(&mut WorldEditor, P) -> Result<Json>,
    ) -> Self {
        Self::new(
            CommandKind::Edit,
            name,
            description,
            move |commands, params| run(&mut commands.world_editor(), params),
        )
    }

    /// Changes what is not part of the scene, such as a tuning or a material, and can be undone as well.
    pub(crate) fn live_edit<P: Reflect>(
        name: &'static str,
        description: &str,
        run: fn(&mut WorldEditor, P) -> Result<Json>,
    ) -> Self {
        Self::new(
            CommandKind::Control,
            name,
            description,
            move |commands, params| run(&mut commands.world_editor(), params),
        )
    }

    pub(crate) fn control<P: Reflect>(
        name: &'static str,
        description: &str,
        run: fn(&mut EditorCommands, P) -> Result<Json>,
    ) -> Self {
        Self::new(CommandKind::Control, name, description, run)
    }

    fn new<P: Reflect>(
        kind: CommandKind,
        name: &'static str,
        description: &str,
        run: impl Fn(&mut EditorCommands, P) -> Result<Json> + 'static,
    ) -> Self {
        Self {
            kind,
            name,
            description: format!("{description}. {}", kind.note()),
            for_editor_only: false,
            input_schema: schema_with_defaults::<P>(),
            validate: |name, params| read_params::<P>(name, params).map(drop),
            run: Rc::new(move |commands, params| run(commands, read_params(name, params)?)),
        }
    }

    pub(crate) fn check_params(&self, params: &Json) -> Result<()> {
        (self.validate)(self.name, params)
    }

    #[must_use]
    pub(crate) fn only_for_editor(mut self) -> Self {
        self.for_editor_only = true;
        self
    }

    /// Describes a parameter by what the world of this game holds, such as the names of its component types.
    #[must_use]
    pub(crate) fn with_parameter_schema(mut self, key: &str, schema: Json) -> Self {
        let parameter = &mut self.input_schema["properties"][key];
        let plain = std::mem::replace(parameter, schema);
        for kept in ["description", "default"] {
            if let Some(value) = plain.get(kept) {
                parameter.set(kept, value.clone());
            }
        }
        self
    }
}

/// Tells what is wrong by the name of the command, as agents do not know that of the parameter struct.
fn read_params<P: Reflect>(command: &str, params: &Json) -> Result<P> {
    read_whole(params, FieldFilter::All).map_err(|error| {
        match error.message.strip_prefix(P::info().name) {
            Some(what) => Error::new(error.code, format!("{command}{what}")),
            None => error,
        }
    })
}

/// The schema of the parameters, with the value that each has when it is left out.
fn schema_with_defaults<P: Reflect>() -> Json {
    let mut schema = P::info().json_schema();
    schema.remove("title");
    for (key, value) in P::default().to_json(FieldFilter::All).members() {
        let says_nothing = match value {
            Json::Null => true,
            Json::String(text) => text.is_empty(),
            Json::Array(_) | Json::Object(_) => value.is_empty(),
            _ => false,
        };
        let is_required = P::info()
            .find_field(key)
            .is_some_and(|field| field.flags.required);
        if !says_nothing && !is_required {
            schema["properties"][key].set("default", value.clone());
        }
    }
    schema
}
