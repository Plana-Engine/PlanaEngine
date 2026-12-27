//! Reads `.behavior.json`.

use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reader::read_object;
use plana_core::reflect::NamedEnum;
use plana_platform::json_library::JsonDocument;

use crate::behavior::{BehaviorCondition, BehaviorDescription, BehaviorTransition};

const SCHEMA_VERSION: i32 = 1;

impl JsonDocument for BehaviorDescription {
    const NAME: &str = "Behavior";

    fn parse(root: &Json, path: &str) -> Result<Self> {
        let (schema_version, behavior) = read_object(root, path, |reader| {
            let schema_version = reader.required::<i32>("SchemaVersion")?;
            let behavior = Self {
                initial_state: reader.required("InitialState")?,
                transitions: reader.array("Transitions", |item| {
                    Ok(BehaviorTransition {
                        from: item.required("From")?,
                        to: item.required("To")?,
                        when: item.required("When")?,
                        after_sec: item.get_or_default("AfterSec")?,
                        event: item.get_or_default("Event")?,
                    })
                })?,
            };
            Ok((schema_version, behavior))
        })?;
        if schema_version != SCHEMA_VERSION {
            bail!("{path}.SchemaVersion: expected {SCHEMA_VERSION}");
        }
        if behavior.initial_state.is_empty() {
            bail!("{path}.InitialState: must name a state");
        }
        for (index, transition) in behavior.transitions.iter().enumerate() {
            behavior.check(transition, &format!("{path}.Transitions[{index}]"))?;
        }
        Ok(behavior)
    }

    fn inspect(&self, out: &mut Json) {
        out.set("InitialState", self.initial_state.text());
        out.set("Transitions", self.transitions.len() as u64);
    }
}

impl BehaviorDescription {
    fn check(&self, transition: &BehaviorTransition, path: &str) -> Result<()> {
        let &BehaviorTransition {
            from,
            to,
            when,
            after_sec,
            event,
        } = transition;
        if from.is_empty() || to.is_empty() {
            bail!("{path}: From and To must name states");
        }
        let is_entered =
            from == self.initial_state || self.transitions.iter().any(|other| other.to == from);
        if !is_entered {
            bail!(
                "{path}.From: no transition leads to state '{from}', and it is not the initial state"
            );
        }
        if after_sec < 0.0 {
            bail!("{path}.AfterSec: must not be negative");
        }
        let waits = matches!(
            when,
            BehaviorCondition::NotSeenFor | BehaviorCondition::TimeInState
        );
        if !waits && after_sec > 0.0 {
            bail!(
                "{path}.AfterSec: only NotSeenFor and TimeInState wait, {} holds at once",
                when.name()
            );
        }
        if (when == BehaviorCondition::Event) == event.is_empty() {
            bail!("{path}.Event: an Event transition, and only one, names its event");
        }
        Ok(())
    }
}
