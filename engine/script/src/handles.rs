//! What a system of a script holds: its queries, resources, senders and engine services. Each works only while its own
//! system runs, so the scheduler knows all that a system touches.

use std::rc::Rc;

use mlua::{
    AnyUserData, IntoLua as _, Lua, LuaString, MetaMethod, MultiValue, Result, Table, UserData,
    UserDataFields, UserDataMethods, Value, Vector,
};
use plana_core::asset_path::PrefabPath;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::random::RandomStream;
use plana_core::reflect::TypeInfo;
use plana_core::string_id::StringId;
use plana_gameplay::player::{Player, PlayerInputs, Players};
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast, RaycastHit};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::scripted::ComponentPlace;
use plana_world::time::FixedTime;
use plana_world::world::World;
use plana_world::world::params::TickRandom;

use crate::definitions::{Asked, TypeRef, asked_of};
use crate::engine_types::TypeKind;
use crate::running::Running;
use crate::values::{
    Entity, Position, entity_of, field_from_lua, field_to_lua, fields_from_lua, fields_to_lua,
    position_of, rotation_of, script_error, vec3_of, vector_of,
};

pub fn running(lua: &Lua) -> Rc<Running> {
    let running = lua.app_data_ref::<Rc<Running>>();
    running.expect("made with the Lua state").clone()
}

pub fn field_index(info: &TypeInfo, key: &str) -> Result<usize> {
    let place = info.fields.iter().position(|field| field.key == key);
    place.ok_or_else(|| {
        let known: Vec<_> = info.fields.iter().map(|field| field.key).collect();
        let problem = plana_core::names::describe_unknown_name("field", key, &known);
        script_error(format!("{}: {problem}", info.name))
    })
}

/// A component of an entity: reading and writing a field goes to the world at once.
struct ComponentValue {
    entity: EntityId,
    component: ComponentPlace,
    info: &'static TypeInfo,
    writes: bool,
    run: u64,
}
impl UserData for ComponentValue {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_meta_method(MetaMethod::Index, |lua, this, key: LuaString| {
            let running = running(lua);
            running.check_run(this.run, this.info.name)?;
            let field = field_index(this.info, &key.to_str()?)?;
            let value = (running.world()).read_component_field(this.entity, this.component, field);
            let value = value.unwrap_or_default();
            field_to_lua(lua, &running, &this.info.fields[field], &value)
        });
        methods.add_meta_method(
            MetaMethod::NewIndex,
            |lua, this, (key, value): (LuaString, Value)| {
                let running = running(lua);
                running.check_run(this.run, this.info.name)?;
                let field = field_index(this.info, &key.to_str()?)?;
                if !this.writes {
                    return Err(script_error(format!(
                        "{name} is only read here: ask for it with plana.write",
                        name = this.info.name
                    )));
                }
                let value = field_from_lua(&this.info.fields[field], &value)?;
                let mut world = running.world_mut();
                let written =
                    world.write_component_field(this.entity, this.component, field, &value);
                written.map_err(|error| {
                    let key = this.info.fields[field].key;
                    script_error(format!("{}.{key}: {error}", this.info.name))
                })?;
                Ok(())
            },
        );
        methods.add_meta_method(MetaMethod::ToString, |_, this, ()| Ok(this.info.name));
    }
}

pub struct ResourceHandle {
    pub owner: usize,
    pub info: &'static TypeInfo,
    pub writes: bool,
}
impl UserData for ResourceHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_meta_method(MetaMethod::Index, |lua, this, key: LuaString| {
            let running = running(lua);
            running.check_system(this.owner, this.info.name)?;
            let field = field_index(this.info, &key.to_str()?)?;
            let value = running.world().read_resource_field(this.info.name, field);
            let value = value.map_err(script_error)?;
            field_to_lua(lua, &running, &this.info.fields[field], &value)
        });
        methods.add_meta_method(
            MetaMethod::NewIndex,
            |lua, this, (key, value): (LuaString, Value)| {
                let running = running(lua);
                running.check_system(this.owner, this.info.name)?;
                let field = field_index(this.info, &key.to_str()?)?;
                if !this.writes {
                    return Err(script_error(format!(
                        "{name} is only read here: ask for it with system:write({name}) (a tuning is changed in its \
                         file)",
                        name = this.info.name
                    )));
                }
                let value = field_from_lua(&this.info.fields[field], &value)?;
                let mut world = running.world_mut();
                let written = world.write_resource_field(this.info.name, field, &value);
                written.map_err(script_error)
            },
        );
        methods.add_meta_method(MetaMethod::ToString, |_, this, ()| Ok(this.info.name));
    }
}

#[derive(Clone)]
pub struct QueryHandle {
    pub owner: usize,
    pub asked: Rc<[Asked]>,
    pub with: Vec<&'static str>,
    pub without: Vec<&'static str>,
}

impl QueryHandle {
    fn places(&self, world: &World) -> Result<Vec<ComponentPlace>> {
        let place = |asked: &Asked| {
            let place = world.find_component(asked.component.info.name);
            place.map_err(script_error)
        };
        self.asked.iter().map(place).collect()
    }

    fn find_all(&self, world: &World, places: &[ComponentPlace]) -> Result<Vec<EntityId>> {
        let find = |name: &&'static str| world.find_component(name).map_err(script_error);
        let needed = self.asked.iter().zip(places);
        let needed = needed.filter(|(asked, _)| !asked.optional);
        let mut needed: Vec<_> = needed.map(|(_, &place)| place).collect();
        for name in &self.with {
            needed.push(find(name)?);
        }
        let mut found = world.entities_with(&needed);
        for name in &self.without {
            let place = find(name)?;
            found.retain(|&entity| !world.has_component(entity, place));
        }
        Ok(found)
    }

    /// The components of the entity, in the order asked for; `nil` for an optional one that it does not have.
    fn values(
        &self,
        lua: &Lua,
        running: &Running,
        places: &[ComponentPlace],
        entity: EntityId,
        values: &mut MultiValue,
    ) -> Result<()> {
        for (asked, &component) in self.asked.iter().zip(places) {
            if asked.optional && !running.world().has_component(entity, component) {
                values.push_back(Value::Nil);
                continue;
            }
            let value = lua.create_userdata(ComponentValue {
                entity,
                component,
                info: asked.component.info,
                writes: asked.writes,
                run: running.run(),
            })?;
            values.push_back(Value::UserData(value));
        }
        Ok(())
    }

    fn filter(this: &AnyUserData, component: &Value, wants: bool) -> Result<Self> {
        let name = asked_of(component)?.component.info.name;
        let mut query = this.borrow::<Self>()?.clone();
        if wants {
            query.with.push(name);
        } else {
            query.without.push(name);
        }
        Ok(query)
    }
}

impl UserData for QueryHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_function("with", |_, (this, component): (AnyUserData, Value)| {
            Self::filter(&this, &component, true)
        });
        methods.add_function("without", |_, (this, component): (AnyUserData, Value)| {
            Self::filter(&this, &component, false)
        });
        methods.add_method("each", |lua, this, ()| {
            let running = running(lua);
            running.check_system(this.owner, "this query")?;
            let places = this.places(&running.world())?;
            let found = this.find_all(&running.world(), &places)?;
            let query = this.clone();
            let next = std::cell::Cell::new(0);
            lua.create_function(move |lua, _: MultiValue| {
                let Some(&entity) = found.get(next.get()) else {
                    return Ok(MultiValue::from_iter([Value::Nil]));
                };
                next.set(next.get() + 1);
                let reference = running.world().entities().make_ref(entity);
                let mut values = MultiValue::from_iter([running.entity_to_lua(lua, reference)?]);
                query.values(lua, &running, &places, entity, &mut values)?;
                Ok(values)
            })
        });
        methods.add_method("get", |lua, this, entity: Value| {
            let running = running(lua);
            running.check_system(this.owner, "this query")?;
            let nothing = || MultiValue::from_iter(this.asked.iter().map(|_| Value::Nil));
            if entity.is_nil() {
                return Ok(nothing());
            }
            let entity = entity_of(&entity)?;
            let places = this.places(&running.world())?;
            let entity = {
                let world = running.world();
                let found = world.entities().resolve(&entity);
                let has_all = |&entity: &EntityId| {
                    let mut asked = this.asked.iter().zip(&places);
                    asked
                        .all(|(asked, &place)| asked.optional || world.has_component(entity, place))
                };
                found.filter(has_all)
            };
            let Some(entity) = entity else {
                return Ok(nothing());
            };
            let mut values = MultiValue::new();
            this.values(lua, &running, &places, entity, &mut values)?;
            Ok(values)
        });
        methods.add_method("count", |lua, this, ()| {
            let running = running(lua);
            running.check_system(this.owner, "this query")?;
            let world = running.world();
            let places = this.places(&world)?;
            Ok(this.find_all(&world, &places)?.len())
        });
    }
}

pub struct MessagesHandle {
    pub owner: usize,
    pub info: &'static TypeInfo,
}
impl UserData for MessagesHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method("list", |lua, this, ()| {
            let running = running(lua);
            running.check_system(this.owner, this.info.name)?;
            let messages = running.world().messages_to_json(this.info.name);
            let messages = messages.map_err(script_error)?;
            let list = lua.create_table()?;
            for message in messages.elements() {
                let message = fields_to_lua(lua, &running, this.info, message)?;
                message.set_readonly(true);
                list.raw_push(message)?;
            }
            Ok(list)
        });
    }
}

pub struct WriterHandle {
    pub owner: usize,
    pub info: &'static TypeInfo,
}
impl UserData for WriterHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method("write", |lua, this, fields: Option<Table>| {
            let running = running(lua);
            running.check_system(this.owner, this.info.name)?;
            let fields = fields_from_lua(this.info, fields.as_ref())?;
            let written = (running.world_mut()).write_message_json(this.info.name, &fields);
            written.map_err(script_error)
        });
    }
}

pub struct SenderHandle {
    pub owner: usize,
    pub info: &'static TypeInfo,
}
impl UserData for SenderHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method("send", |lua, this, fields: Option<Table>| {
            let running = running(lua);
            running.check_system(this.owner, this.info.name)?;
            let fields = fields_from_lua(this.info, fields.as_ref())?;
            let sent = (running.world_mut()).send_request_json(this.info.name, &fields);
            sent.map_err(script_error)
        });
    }
}

pub struct TimeHandle {
    pub owner: usize,
}
impl UserData for TimeHandle {
    fn add_fields<F: UserDataFields<Self>>(fields: &mut F) {
        fn read<T>(read: impl Fn(&FixedTime) -> T) -> impl Fn(&Lua, &TimeHandle) -> Result<T> {
            move |lua, this| {
                let running = running(lua);
                running.check_system(this.owner, "the time")?;
                let world = running.world();
                Ok(read(world.resource().expect("every world has a time")))
            }
        }
        // From the exact step, as a script counts in float64.
        let delta_sec = |time: &FixedTime| {
            if time.is_paused() { 0.0 } else { time.step_sec }
        };
        fields.add_field_method_get("DeltaSec", read(delta_sec));
        fields.add_field_method_get("Tick", read(|time| time.tick as f64));
    }
}

/// Numbers that are the same whenever this tick runs again.
pub struct RandomHandle {
    pub owner: usize,
}
impl UserData for RandomHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method(
            "stream",
            |lua, this, (entity, salt): (Entity, Option<u32>)| {
                let running = running(lua);
                running.check_system(this.owner, "random")?;
                let random = running.world_mut().split::<TickRandom>();
                Ok(Stream(
                    random.stream(entity.0.id, u64::from(salt.unwrap_or(0))),
                ))
            },
        );
    }
}
struct Stream(RandomStream);
impl UserData for Stream {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method_mut("number", |_, this, (low, high): (f32, f32)| {
            Ok(this.0.next_f32_in(low, high))
        });
        methods.add_method_mut("integer", |_, this, (low, high): (i32, i32)| {
            Ok(this.0.next_i32_in(low, high))
        });
    }
}

pub struct PhysicsHandle {
    pub owner: usize,
}

impl PhysicsHandle {
    fn cast(
        &self,
        lua: &Lua,
        ignore: Option<Table>,
        ray: impl FnOnce(PhysicsQueryFilter) -> Option<Raycast>,
    ) -> Result<Value> {
        let running = running(lua);
        running.check_system(self.owner, "physics")?;
        let world = running.world();
        let mut ignored = Vec::new();
        for entity in ignore.iter().flat_map(Table::sequence_values::<Entity>) {
            ignored.extend(world.entities().resolve(&entity?.0));
        }
        let filter = PhysicsQueryFilter {
            ignore: &ignored,
            ..PhysicsQueryFilter::default()
        };
        let physics = Physics::of(&world);
        let hit =
            ray(filter).and_then(|ray| physics.and_then(|physics| physics.raycast_closest(&ray)));
        hit.map_or(Ok(Value::Nil), |hit| {
            hit_to_lua(lua, &running, &world, &hit)
        })
    }
}

fn hit_to_lua(lua: &Lua, running: &Running, world: &World, hit: &RaycastHit) -> Result<Value> {
    let table = lua.create_table()?;
    let entity = world.entities().make_ref(hit.entity);
    table.raw_set("Entity", running.entity_to_lua(lua, entity)?)?;
    table.raw_set("Position", Position(hit.position).into_lua(lua)?)?;
    table.raw_set("Normal", vector_of(hit.normal))?;
    table.raw_set("DistanceM", hit.distance_m)?;
    table.set_readonly(true);
    Ok(Value::Table(table))
}

impl UserData for PhysicsHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method(
            "raycast",
            |lua, this, (from, direction, max_distance_m, ignore): (Position, Vector, f64, Option<Table>)| {
                this.cast(lua, ignore, |filter| {
                    Some(Raycast {
                        origin: from.0,
                        direction: vec3_of(direction),
                        max_distance_m,
                        filter,
                    })
                })
            },
        );
        methods.add_method(
            "raycast_between",
            |lua, this, (from, to, ignore): (Position, Position, Option<Table>)| {
                this.cast(lua, ignore, |filter| {
                    Some(Raycast::between(from.0, to.0, 0.0, filter))
                })
            },
        );
    }
}

pub struct PlayersHandle {
    pub owner: usize,
}
impl UserData for PlayersHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method("list", |lua, this, ()| {
            let running = running(lua);
            running.check_system(this.owner, "players")?;
            let world = running.world();
            let list = lua.create_table()?;
            for (player, _) in Players::of(&world).iter() {
                let player = world.entities().make_ref(player);
                list.raw_push(running.entity_to_lua(lua, player)?)?;
            }
            Ok(list)
        });
        methods.add_method("controlled_by", |lua, this, player: Entity| {
            let running = running(lua);
            running.check_system(this.owner, "players")?;
            let world = running.world();
            let player = world.entities().resolve(&player.0);
            let player = player.and_then(|player| world.get::<Player>(player));
            let character = player.and_then(|player| Players::of(&world).controlled_by(player));
            character.map_or(Ok(Value::Nil), |character| {
                running.entity_to_lua(lua, world.entities().make_ref(character))
            })
        });
        methods.add_method("controlling", |lua, this, character: Entity| {
            let running = running(lua);
            running.check_system(this.owner, "players")?;
            let world = running.world();
            let character = world.entities().resolve(&character.0);
            let players = Players::of(&world);
            let player = character.and_then(|character| players.controlling(character));
            player.map_or(Ok(Value::Nil), |(player, _)| {
                running.entity_to_lua(lua, world.entities().make_ref(player))
            })
        });
    }
}

pub struct InputHandle {
    pub owner: usize,
}
impl InputHandle {
    fn of_player<T>(
        &self,
        lua: &Lua,
        player: Entity,
        read: impl FnOnce(&plana_world::input::actions::ResolvedInputActions) -> T,
    ) -> Result<T> {
        let running = running(lua);
        running.check_system(self.owner, "input")?;
        let world = running.world();
        let found = world.entities().resolve(&player.0);
        let found = found.and_then(|player| world.get::<Player>(player));
        let found = found.ok_or_else(|| {
            script_error("input is asked of a player (players:list()), not of a character")
        })?;
        let inputs: &PlayerInputs = world.resource().expect("the runtime reads the input");
        Ok(read(inputs.for_player(found)))
    }
}
impl UserData for InputHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method(
            "pressed",
            |lua, this, (player, action): (Entity, String)| {
                let action = StringId::new(&action);
                this.of_player(lua, player, |input| input.was_action_pressed(action))
            },
        );
        methods.add_method("down", |lua, this, (player, action): (Entity, String)| {
            let action = StringId::new(&action);
            this.of_player(lua, player, |input| input.is_action_down(action))
        });
        methods.add_method(
            "released",
            |lua, this, (player, action): (Entity, String)| {
                let action = StringId::new(&action);
                this.of_player(lua, player, |input| input.was_action_released(action))
            },
        );
        methods.add_method("axis", |lua, this, (player, axis): (Entity, String)| {
            let axis = StringId::new(&axis);
            this.of_player(lua, player, |input| input.axis(axis))
        });
        methods.add_method("move", |lua, this, player: Entity| {
            this.of_player(lua, player, |input| {
                Vector::new(input.move_vector.x, input.move_vector.y, 0.0)
            })
        });
        methods.add_method("look", |lua, this, player: Entity| {
            this.of_player(lua, player, |input| {
                Vector::new(input.look_delta.x, input.look_delta.y, 0.0)
            })
        });
    }
}

pub struct SpawnsHandle {
    pub owner: usize,
}
impl UserData for SpawnsHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method("joining", |lua, this, ()| {
            let running = running(lua);
            running.check_system(this.owner, "player_spawns")?;
            let joining = running.world_mut().split::<PlayerSpawns>().joining();
            let world = running.world();
            let list = lua.create_table()?;
            for player in joining {
                let player = world.entities().make_ref(player);
                list.raw_push(running.entity_to_lua(lua, player)?)?;
            }
            Ok(list)
        });
        methods.add_method(
            "spawn_at_start",
            |lua, this, (player, prefab): (Entity, String)| {
                let running = running(lua);
                running.check_system(this.owner, "player_spawns")?;
                let mut world = running.world_mut();
                if let Some(player) = world.entities().resolve(&player.0) {
                    let prefab = PrefabPath::from_text(prefab);
                    (world.split::<PlayerSpawns>()).spawn_at_start(player, &prefab);
                }
                Ok(())
            },
        );
    }
}

pub struct CommandsHandle {
    pub owner: usize,
}

fn spawn_options(options: Option<&Table>) -> Result<SpawnOptions> {
    let mut made = SpawnOptions::default();
    let Some(options) = options else {
        return Ok(made);
    };
    for pair in options.pairs::<String, Value>() {
        let (option, value) = pair?;
        let vector = || {
            let wrong = || script_error(format!("spawn_prefab: {option} is a vector"));
            value.as_vector().ok_or_else(wrong)
        };
        match option.as_str() {
            "Position" => made.position = position_of(&value)?,
            "Rotation" => made.rotation = Some(rotation_of(vector()?)),
            "Scale" => made.scale = Some(vec3_of(vector()?)),
            "Name" => made.name = value.to_string()?,
            "Parent" => made.parent = Some(entity_of(&value)?),
            _ => {
                return Err(script_error(format!(
                    "spawn_prefab: unknown option '{option}' (known: Position, Rotation, Scale, Name, Parent)"
                )));
            }
        }
    }
    Ok(made)
}

fn open_component(value: &Value) -> Result<TypeRef> {
    let component = asked_of(value)?.component;
    if component.kind == TypeKind::EngineState {
        let name = component.info.name;
        return Err(script_error(format!(
            "{name} is engine state that comes and goes by itself"
        )));
    }
    Ok(component)
}

impl UserData for CommandsHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        methods.add_method(
            "spawn_prefab",
            |lua, this, (prefab, options): (String, Option<Table>)| {
                let running = running(lua);
                running.check_system(this.owner, "commands")?;
                let options = spawn_options(options.as_ref())?;
                let prefab = PrefabPath::from_text(prefab);
                let made: EntityRef = running.world().commands().spawn_prefab(&prefab, options);
                running.entity_to_lua(lua, made)
            },
        );
        methods.add_method("despawn", |lua, this, entity: Entity| {
            let running = running(lua);
            running.check_system(this.owner, "commands")?;
            running.world().commands().despawn(entity.0);
            Ok(())
        });
        methods.add_method(
            "insert",
            |lua, this, (entity, component, fields): (Entity, Value, Option<Table>)| {
                let running = running(lua);
                running.check_system(this.owner, "commands")?;
                let info = open_component(&component)?.info;
                let fields = fields_from_lua(info, fields.as_ref())?;
                let queued = (running.world()).queue_component(entity.0, info.name, fields);
                queued.map_err(script_error)
            },
        );
        methods.add_method(
            "remove",
            |lua, this, (entity, component): (Entity, Value)| {
                let running = running(lua);
                running.check_system(this.owner, "commands")?;
                let info = open_component(&component)?.info;
                running.world().queue_component_removal(entity.0, info.name);
                Ok(())
            },
        );
    }
}

/// `plana.position` and the helpers for the vectors that rotations are in a script.
pub fn add_values(lua: &Lua, plana: &Table) -> Result<()> {
    let position = lua
        .create_function(|_, (x, y, z): (f64, f64, f64)| Ok(Position(WorldPosition { x, y, z })))?;
    plana.set("position", position)?;
    let forward = lua
        .create_function(|_, degrees: Vector| Ok(vector_of(rotation_of(degrees) * Vec3::NEG_Z)))?;
    plana.set("forward_of", forward)?;
    let toward = lua.create_function(|_, direction: Vector| {
        let direction = vec3_of(direction);
        let flat = direction.x.hypot(direction.z);
        let yaw = (-direction.x).atan2(-direction.z).to_degrees();
        let pitch = direction.y.atan2(flat).to_degrees();
        Ok(Vector::new(pitch, yaw, 0.0))
    })?;
    plana.set("rotation_toward", toward)
}
