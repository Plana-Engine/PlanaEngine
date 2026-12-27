use std::collections::BTreeSet;

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, TypeInfo};
use plana_core::string_id::StringId;
use plana_world::entity::EntityId;
use plana_world::pool::AnyPool;
use plana_world::world::World;

use super::reading::has_state;
use crate::game_state::GameState;

/// Takes out of a Fast Restart file what the changed game no longer knows, and says what that was.
///
/// What is not an object stays as it is; reading the save then says so.
pub(super) fn drop_unknown(root: &mut Json, world: &World) -> Vec<String> {
    let mut dropper = Dropper::default();
    dropper.drop_game_state(root, world);
    if let Some(resources) = root.find_mut("GameResources")
        && resources.is_object()
    {
        dropper.drop_from_members(
            resources,
            "game resource",
            |name| world.game_resource_type(name),
            |name, fields| {
                let read = world.read_game_resources(&only(name, fields), FieldFilter::All);
                read.map(|_| ())
            },
        );
    }
    if let Some(Json::Array(entities)) = root.find_mut("Entities") {
        for components in entities
            .iter_mut()
            .filter_map(|entity| entity.find_mut("Components"))
            .filter(|components| components.is_object())
        {
            dropper.drop_from_members(
                components,
                "component",
                |name| world.pool_by_name(name).map(AnyPool::info),
                |name, fields| {
                    let pool = world
                        .pool_by_name(name)
                        .ok_or_else(|| Error::new(ErrorCode::NotFound, name))?;
                    pool.patched(EntityId::default(), fields, FieldFilter::All)
                        .map(|_| ())
                },
            );
        }
    }
    dropper.dropped.into_iter().collect()
}

#[derive(Default)]
struct Dropper {
    dropped: BTreeSet<String>,
}

impl Dropper {
    fn drop_game_state(&mut self, root: &mut Json, world: &World) {
        let named = |root: &Json, key: &str| root.get(key).as_str().map(StringId::new);
        if let Some(state) = named(root, "GameState")
            && !has_state(world, state)
        {
            self.dropped.insert(format!(
                "game state '{state}': not a state of this game; the game starts in its initial state"
            ));
            root.remove("GameState");
            root.remove("GamePause");
        }
        if let Some(pause) = named(root, "GamePause")
            && !world
                .resource::<GameState>()
                .is_some_and(|states| states.has_pause(pause))
        {
            self.dropped.insert(format!(
                "game pause '{pause}': not a pause of this game; the game starts unpaused"
            ));
            root.remove("GamePause");
        }
    }

    fn drop_from_members(
        &mut self,
        members: &mut Json,
        what: &str,
        find_type: impl Fn(&str) -> Option<&'static TypeInfo>,
        check: impl Fn(&str, &Json) -> Result<()>,
    ) {
        members.members_mut().retain(|name, fields| {
            let Some(info) = find_type(name) else {
                self.dropped
                    .insert(format!("{name}: no such {what} in this build"));
                return false;
            };
            self.drop_untaken_fields(info, fields, |fields| check(name, fields));
            true
        });
    }

    fn drop_untaken_fields(
        &mut self,
        info: &TypeInfo,
        fields: &mut Json,
        check: impl Fn(&Json) -> Result<()>,
    ) {
        let name = info.name;
        if !fields.is_object() {
            self.dropped
                .insert(format!("{name}: not an object of fields"));
            *fields = Json::object();
            return;
        }
        if check(fields).is_ok() {
            return;
        }
        fields.members_mut().retain(|key, value| {
            if info.fields.iter().all(|field| field.key != key) {
                self.dropped
                    .insert(format!("{name}.{key}: no such field in this build"));
                return false;
            }
            let taken = check(&only(key, value));
            if let Err(error) = &taken {
                self.dropped.insert(format!("{name}.{key}: {error}"));
            }
            taken.is_ok()
        });
    }
}

fn only(key: &str, value: &Json) -> Json {
    let mut object = Json::object();
    object.set(key, value.clone());
    object
}
