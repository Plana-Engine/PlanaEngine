//! The types of the engine that a script can name.

use plana_core::names::describe_unknown_name;
use plana_core::reflect::TypeInfo;
use plana_world::world::World;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TypeKind {
    Component,
    /// Engine state that only its module writes.
    EngineState,
    Resource,
    Tuning,
    Request,
    Message,
}

#[derive(Clone, Default)]
pub struct EngineTypes {
    pub types: Vec<(TypeKind, &'static TypeInfo)>,
}

impl EngineTypes {
    /// Of a world without a game.
    pub fn of(world: &World) -> Self {
        let components = world.component_types().into_iter().map(|info| {
            let pool = world.pool_by_name(info.name);
            let is_owned = pool.is_some_and(plana_world::pool::AnyPool::is_owned);
            let kind = if is_owned {
                TypeKind::EngineState
            } else {
                TypeKind::Component
            };
            (kind, info)
        });
        let requests = world.request_types().into_iter();
        let messages = world.message_types().into_iter();
        let types = components
            .chain(requests.map(|info| (TypeKind::Request, info)))
            .chain(messages.map(|info| (TypeKind::Message, info)))
            .collect();
        Self { types }
    }

    pub fn find(&self, name: &str) -> Option<(TypeKind, &'static TypeInfo)> {
        self.types
            .iter()
            .copied()
            .find(|(_, info)| info.name == name)
    }

    pub fn describe_unknown(&self, name: &str) -> String {
        let mut known: Vec<_> = self.types.iter().map(|(_, info)| info.name).collect();
        known.extend(super::definitions::FUNCTIONS);
        let closest = plana_core::names::find_closest_name(name, known.iter().copied());
        closest.map_or_else(
            || describe_unknown_name("name of plana", name, &known),
            |closest| format!("plana has no '{name}'; did you mean plana.{closest}?"),
        )
    }
}
