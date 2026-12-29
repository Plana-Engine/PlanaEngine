use std::rc::Rc;

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::Reflect as _;
use plana_world::components::Replicated;

use crate::replicated_types::ReplicatedTypes;

/// What the values of one component, or of one game resource, took on the line to all other machines.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ComponentTraffic {
    pub name: &'static str,
    /// How many values were sent, each once for every machine that got it.
    pub values: u32,
    pub bits: u64,
}

impl ComponentTraffic {
    pub fn bytes(&self) -> u64 {
        self.bits.div_ceil(8)
    }
}

/// What this machine sent in one second.
#[derive(Clone, Debug, Default)]
pub struct SentTraffic {
    /// Everything, so also what names the entities, messages and answers.
    pub bytes: u64,
    /// The largest first.
    pub components: Vec<ComponentTraffic>,
}

impl SentTraffic {
    pub fn describe(&self) -> Json {
        let components = self.components.iter().map(|component| {
            json_object! {
                "name": component.name,
                "values": component.values,
                "bytes": component.bytes(),
            }
        });
        json_object! {
            "bytes": self.bytes,
            "components": components.collect::<Vec<_>>(),
        }
    }
}

/// Adds up the values that go out, by the group of their field.
pub(crate) struct TrafficCount {
    types: Rc<ReplicatedTypes>,
    /// One for each group, and one for the owners of the entities.
    sums: Vec<ComponentTraffic>,
}

impl TrafficCount {
    pub fn new(types: Rc<ReplicatedTypes>) -> Self {
        let names = types.groups().iter().map(|group| group.info.name);
        let sums = names
            .chain([Replicated::NAME])
            .map(|name| ComponentTraffic {
                name,
                ..ComponentTraffic::default()
            });
        Self {
            sums: sums.collect(),
            types,
        }
    }

    /// The number after the last field stands for the owner.
    pub fn add(&mut self, field: u32, bit_count: usize) {
        let group = if field < self.types.field_count() {
            self.types.field(field).group
        } else {
            self.types.groups().len()
        };
        self.sums[group].values += 1;
        self.sums[group].bits += bit_count as u64;
    }

    /// The largest first, and starts again from nothing.
    pub fn take(&mut self) -> Vec<ComponentTraffic> {
        let mut sent = Vec::new();
        for sum in &mut self.sums {
            if sum.values > 0 {
                sent.push(*sum);
            }
            (sum.values, sum.bits) = (0, 0);
        }
        sent.sort_by_key(|sum| std::cmp::Reverse(sum.bits));
        sent
    }
}
