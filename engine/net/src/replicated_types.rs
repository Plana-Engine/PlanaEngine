use std::fmt::Write;
use std::ops::Range;

use plana_core::hash::hash_string64;
use plana_core::reflect::{FieldDecider, FieldInfo, Reflect, Replication, TypeInfo};
use plana_world::components::{BoneSocket, ChildOf, Transform};
use plana_world::world::World;

/// Bumped whenever the layout of a packet changes.
const PROTOCOL_VERSION: u32 = 7;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum GroupKind {
    /// The first field says whether the entity has the component.
    Component,
    /// Runtime state of an engine module, which comes and goes with the component it belongs to.
    OwnedComponent,
    Resource,
}

/// A component or game resource with replicated fields.
pub struct Group {
    pub info: &'static TypeInfo,
    pub kind: GroupKind,
    pub fields: Range<u32>,
}

impl Group {
    pub fn presence_field(&self) -> Option<u32> {
        (self.kind == GroupKind::Component).then_some(self.fields.start)
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum TransformPart {
    Position,
    Rotation,
    TeleportSerial,
}

#[derive(Clone, Copy)]
pub struct ReplicatedField {
    pub group: usize,
    /// In `TypeInfo::fields`; `None` for the presence of the component.
    pub index: Option<usize>,
    pub rule: Replication,
    /// Of a component that says what the Transform is relative to.
    pub names_parent: bool,
    /// Moves smoothly instead of being set.
    pub transform_part: Option<TransformPart>,
}

/// Every replicated field, numbered the same way on every machine that runs the same game: it travels as its number.
pub struct ReplicatedTypes {
    groups: Vec<Group>,
    fields: Vec<ReplicatedField>,
    messages: Vec<&'static TypeInfo>,
    hash: u64,
}

impl ReplicatedTypes {
    pub fn new(world: &World) -> Self {
        let mut types = Self {
            groups: Vec::new(),
            fields: Vec::new(),
            messages: world.shared_message_types(),
            hash: 0,
        };
        for info in world.component_types() {
            let is_owned = world
                .pool_by_name(info.name)
                .is_some_and(plana_world::pool::AnyPool::is_owned);
            types.add(
                info,
                if is_owned {
                    GroupKind::OwnedComponent
                } else {
                    GroupKind::Component
                },
            );
        }
        for info in world.game_resource_types() {
            types.add(info, GroupKind::Resource);
        }
        types.hash = hash_string64(&types.describe());
        types
    }

    pub fn groups(&self) -> &[Group] {
        &self.groups
    }
    pub fn presence_fields(&self) -> impl Iterator<Item = u32> {
        self.groups.iter().filter_map(Group::presence_field)
    }
    pub fn shares_component(&self, name: &str) -> bool {
        self.groups
            .iter()
            .any(|group| group.kind == GroupKind::Component && group.info.name == name)
    }
    pub fn group_of(&self, field: u32) -> &Group {
        &self.groups[self.field(field).group]
    }
    pub fn field(&self, field: u32) -> &ReplicatedField {
        &self.fields[field as usize]
    }
    pub fn field_count(&self) -> u32 {
        self.fields.len() as u32
    }
    pub fn is_owner_decided(&self, field: u32) -> bool {
        self.field(field).rule.decided_by == FieldDecider::Owner
    }
    /// Two machines understand each other only with the same hash.
    pub fn hash(&self) -> u64 {
        self.hash
    }

    fn add(&mut self, info: &'static TypeInfo, kind: GroupKind) {
        if !info.has_replicated_field() {
            return;
        }
        let group = self.groups.len();
        let names_parent = [ChildOf::NAME, BoneSocket::NAME].contains(&info.name);
        let start = self.field_count();
        if kind == GroupKind::Component {
            self.fields.push(ReplicatedField {
                group,
                index: None,
                rule: Replication::default(),
                names_parent,
                transform_part: None,
            });
        }
        for (index, field) in info.fields.iter().enumerate() {
            let Some(rule) = field.replication else {
                continue;
            };
            assert!(
                kind != GroupKind::Resource || rule.decided_by == FieldDecider::Host,
                "{}.{}: no machine owns a game resource, so the host decides its fields",
                info.name,
                field.key
            );
            self.fields.push(ReplicatedField {
                group,
                index: Some(index),
                rule,
                names_parent,
                transform_part: transform_part(info, field),
            });
        }
        self.groups.push(Group {
            info,
            kind,
            fields: start..self.field_count(),
        });
    }

    fn describe(&self) -> String {
        let mut text = format!("{PROTOCOL_VERSION}\n");
        for field in &self.fields {
            let info = self.groups[field.group].info;
            text.push_str(info.name);
            if let Some(index) = field.index {
                describe_field(&mut text, &info.fields[index]);
            }
            text.push('\n');
        }
        for message in &self.messages {
            text.push_str(message.name);
            for field in &message.fields {
                describe_field(&mut text, field);
            }
            text.push('\n');
        }
        text
    }
}

fn describe_field(text: &mut String, field: &FieldInfo) {
    let FieldInfo {
        key,
        kind,
        element_kind,
        enum_names,
        ..
    } = field;
    let rule = field.replication.unwrap_or_default();
    let _ = write!(
        text,
        ".{key} {kind:?} {element_kind:?} {:?} {} {}",
        rule.decided_by,
        rule.precision,
        enum_names.join(" ")
    );
}

fn transform_part(info: &TypeInfo, field: &FieldInfo) -> Option<TransformPart> {
    if info.name != Transform::NAME {
        return None;
    }
    match field.key {
        "position" => Some(TransformPart::Position),
        "rotation" => Some(TransformPart::Rotation),
        "teleport_serial" => Some(TransformPart::TeleportSerial),
        _ => None,
    }
}
