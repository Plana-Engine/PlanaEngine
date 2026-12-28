//! A system of a script: what it asks for, when it runs and its function.

use std::cell::RefCell;
use std::rc::Rc;

use mlua::{AnyUserData, Function, Lua, MultiValue, Result, UserData, UserDataMethods, Value};
use plana_core::string_id::StringId;
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_physics::queries::Physics;
use plana_world::pool::Open;
use plana_world::system::{Access, Accessed, SystemStage};
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, SystemParam, TickRandom};

use crate::definitions::{SharedDefinitions, TypeRef, asked_of, type_ref_of};
use crate::engine_types::TypeKind;
use crate::handles::{
    CommandsHandle, InputHandle, MessagesHandle, PhysicsHandle, PlayersHandle, QueryHandle,
    RandomHandle, ResourceHandle, SenderHandle, SpawnsHandle, TimeHandle, WriterHandle,
};
use crate::values::script_error;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum When {
    InStage(SystemStage),
    Entered(StringId),
    Left(StringId),
    PlayerJoined,
    /// The engine's own system that lets players walk.
    CharacterInput,
}

const STAGES: [(&str, SystemStage); 6] = [
    ("Input", SystemStage::Input),
    ("PrePhysics", SystemStage::PrePhysics),
    ("Physics", SystemStage::Physics),
    ("PostPhysics", SystemStage::PostPhysics),
    ("Gameplay", SystemStage::Gameplay),
    ("Animation", SystemStage::Animation),
];

impl When {
    pub fn in_stage(name: &str) -> Result<Self> {
        let known = STAGES.iter().find(|(known, _)| *known == name);
        known
            .map(|&(_, stage)| Self::InStage(stage))
            .ok_or_else(|| {
                let names = STAGES.map(|(name, _)| name).join(", ");
                script_error(format!("there is no stage '{name}' (known: {names})"))
            })
    }
}

pub struct SystemDefinition {
    pub name: String,
    pub when: When,
    pub access: Access,
    pub after: Vec<String>,
    pub before: Vec<String>,
    pub only_in: Option<StringId>,
    pub run: Option<Function>,
}

fn add<T: PartialEq>(list: &mut Vec<T>, entry: T) {
    if !list.contains(&entry) {
        list.push(entry);
    }
}

impl SystemDefinition {
    pub fn new(name: &str, when: When) -> Self {
        Self {
            name: name.to_owned(),
            when,
            access: Access::default(),
            after: Vec::new(),
            before: Vec::new(),
            only_in: None,
            run: None,
        }
    }

    /// A script holds no references into the world, so it may read in one place what it writes in another.
    fn uses(&mut self, asked: Access) {
        let access = &mut self.access;
        asked
            .reads
            .into_iter()
            .for_each(|data| add(&mut access.reads, data));
        asked
            .writes
            .into_iter()
            .for_each(|data| add(&mut access.writes, data));
        asked
            .sends
            .into_iter()
            .for_each(|name| add(&mut access.sends, name));
        for name in asked.read_messages {
            add(&mut access.read_messages, name);
        }
        for name in asked.written_messages {
            add(&mut access.written_messages, name);
        }
        let writes = &access.writes;
        access.reads.retain(|data| !writes.contains(data));
    }

    fn uses_param<P: SystemParam<Open>>(&mut self) {
        let mut asked = Access::default();
        P::declare(&mut asked);
        self.uses(asked);
    }
}

/// What `plana.system` gives.
pub struct SystemHandle {
    /// In the list of the game's systems.
    pub place: usize,
    pub system: Rc<RefCell<SystemDefinition>>,
    pub definitions: SharedDefinitions,
}

impl SystemHandle {
    fn change(&self, change: impl FnOnce(&mut SystemDefinition)) -> Result<()> {
        if self.definitions.borrow().closed {
            return Err(script_error(
                "a system asks for what it uses while the scripts are read, not while it runs",
            ));
        }
        change(&mut self.system.borrow_mut());
        Ok(())
    }

    fn type_of(value: &Value, kinds: &[TypeKind], what: &str) -> Result<TypeRef> {
        let given = type_ref_of(value)?;
        if kinds.contains(&given.kind) {
            return Ok(given);
        }
        Err(script_error(format!(
            "expected {what}; {} is a {:?}",
            given.info.name, given.kind
        )))
    }
}

impl UserData for SystemHandle {
    fn add_methods<M: UserDataMethods<Self>>(methods: &mut M) {
        add_order(methods);
        add_data(methods);
        add_services(methods);
    }
}

fn add_order<M: UserDataMethods<SystemHandle>>(methods: &mut M) {
    methods.add_function("after", |_, (this, name): (AnyUserData, String)| {
        this.borrow::<SystemHandle>()?
            .change(|system| system.after.push(name))?;
        Ok(this)
    });
    methods.add_function("before", |_, (this, name): (AnyUserData, String)| {
        this.borrow::<SystemHandle>()?
            .change(|system| system.before.push(name))?;
        Ok(this)
    });
    methods.add_function("only_in", |_, (this, state): (AnyUserData, String)| {
        {
            let handle = this.borrow::<SystemHandle>()?;
            let state = handle.definitions.borrow().check_state(&state)?;
            handle.change(|system| system.only_in = Some(state))?;
        }
        Ok(this)
    });
    methods.add_method("run", |_, this, run: Function| {
        if this.system.borrow().when == When::CharacterInput {
            return Err(script_error("the engine has the function of this system"));
        }
        this.change(|system| system.run = Some(run))
    });
}

fn add_data<M: UserDataMethods<SystemHandle>>(methods: &mut M) {
    methods.add_method("query", |_, this, asked: MultiValue| {
        let asked: Vec<_> = asked.iter().map(asked_of).collect::<Result<_>>()?;
        if asked.is_empty() {
            return Err(script_error("a query names at least one component"));
        }
        let mut access = Access::default();
        for one in &asked {
            let data = Accessed::Component(one.component.info.name);
            if one.writes {
                access.writes.push(data);
            } else {
                access.reads.push(data);
            }
        }
        this.change(|system| system.uses(access))?;
        Ok(QueryHandle {
            owner: this.place,
            asked: asked.into(),
            with: Vec::new(),
            without: Vec::new(),
        })
    });
    methods.add_method("read", |_, this, resource: Value| {
        let kinds = [TypeKind::Resource, TypeKind::Tuning];
        let resource = SystemHandle::type_of(&resource, &kinds, "a resource or a tuning")?;
        this.change(|system| {
            let mut access = Access::default();
            access.read(Accessed::Resource(resource.info.name));
            system.uses(access);
        })?;
        Ok(ResourceHandle {
            owner: this.place,
            info: resource.info,
            writes: false,
        })
    });
    methods.add_method("write", |_, this, resource: Value| {
        let what = "a resource (a tuning is only read)";
        let resource = SystemHandle::type_of(&resource, &[TypeKind::Resource], what)?;
        this.change(|system| {
            let mut access = Access::default();
            access.write(Accessed::Resource(resource.info.name));
            system.uses(access);
        })?;
        Ok(ResourceHandle {
            owner: this.place,
            info: resource.info,
            writes: true,
        })
    });
    methods.add_method("messages", |_, this, message: Value| {
        let info = SystemHandle::type_of(&message, &[TypeKind::Message], "a message")?.info;
        this.change(|system| {
            let mut access = Access::default();
            access.read_message(info.name);
            system.uses(access);
        })?;
        Ok(MessagesHandle {
            owner: this.place,
            info,
        })
    });
    methods.add_method("message_writer", |_, this, message: Value| {
        let info = SystemHandle::type_of(&message, &[TypeKind::Message], "a message")?.info;
        this.change(|system| {
            let mut access = Access::default();
            access.write_message(info.name);
            system.uses(access);
        })?;
        Ok(WriterHandle {
            owner: this.place,
            info,
        })
    });
    methods.add_method("sender", |_, this, request: Value| {
        let info = SystemHandle::type_of(&request, &[TypeKind::Request], "a request")?.info;
        this.change(|system| {
            let mut access = Access::default();
            access.send(info.name);
            system.uses(access);
        })?;
        Ok(SenderHandle {
            owner: this.place,
            info,
        })
    });
}

fn add_services<M: UserDataMethods<SystemHandle>>(methods: &mut M) {
    methods.add_method("commands", |_: &Lua, this, ()| {
        this.change(|_| ())?;
        Ok(CommandsHandle { owner: this.place })
    });
    methods.add_method("time", |_, this, ()| {
        this.change(SystemDefinition::uses_param::<Res<FixedTime>>)?;
        Ok(TimeHandle { owner: this.place })
    });
    methods.add_method("random", |_, this, ()| {
        this.change(SystemDefinition::uses_param::<TickRandom>)?;
        Ok(RandomHandle { owner: this.place })
    });
    methods.add_method("physics", |_, this, ()| {
        this.change(SystemDefinition::uses_param::<Physics>)?;
        Ok(PhysicsHandle { owner: this.place })
    });
    methods.add_method("players", |_, this, ()| {
        this.change(SystemDefinition::uses_param::<Players>)?;
        Ok(PlayersHandle { owner: this.place })
    });
    methods.add_method("input", |_, this, ()| {
        this.change(|system| {
            system.uses_param::<Players>();
            system.uses_param::<Res<PlayerInputs>>();
        })?;
        Ok(InputHandle { owner: this.place })
    });
    methods.add_method("player_spawns", |_, this, ()| {
        this.change(SystemDefinition::uses_param::<PlayerSpawns>)?;
        Ok(SpawnsHandle { owner: this.place })
    });
}
