//! Reads `.behavior.json`.

use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::reader::read_object;
use plana_core::string_id::StringId;
use plana_world::NamedEnum;

use crate::behavior::{BehaviorCondition, BehaviorDescription, BehaviorTransition};

const SCHEMA_VERSION: i32 = 1;

#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
enum ConditionName {
    SeesTarget,
    NotSeenFor,
    HearsNoise,
    Arrived,
    Unreachable,
    TimeInState,
    Event,
}

/// A transition as the file has it.
struct TransitionEntry {
    from: StringId,
    to: StringId,
    when: ConditionName,
    after_sec: f32,
    event: Option<StringId>,
}

impl JsonDocument for BehaviorDescription {
    const NAME: &str = "Behavior";

    fn parse(root: &Json, path: &str) -> Result<Self> {
        let (schema_version, initial_state, entries) = read_object(root, path, |reader| {
            let schema_version = reader.required::<i32>("schema_version")?;
            let initial_state = reader.required::<StringId>("initial_state")?;
            let entries = reader.array("transitions", |item| {
                Ok(TransitionEntry {
                    from: item.required("from")?,
                    to: item.required("to")?,
                    when: item.required("when")?,
                    after_sec: item.get_or_default("after_sec")?,
                    event: item.get("event")?,
                })
            })?;
            Ok((schema_version, initial_state, entries))
        })?;
        if schema_version != SCHEMA_VERSION {
            bail!("{path}.schema_version: expected {SCHEMA_VERSION}");
        }
        if initial_state.is_empty() {
            bail!("{path}.initial_state: must name a state");
        }
        let is_entered = |state: StringId| {
            state == initial_state || entries.iter().any(|entry| entry.to == state)
        };
        let transitions = entries.iter().enumerate().map(|(index, entry)| {
            entry.to_transition(is_entered, &format!("{path}.transitions[{index}]"))
        });
        Ok(Self {
            initial_state,
            transitions: transitions.collect::<Result<_>>()?,
        })
    }

    fn inspect(&self, out: &mut Json) {
        out.set("initial_state", self.initial_state.text());
        out.set("transitions", self.transitions.len() as u64);
    }
}

impl TransitionEntry {
    fn to_transition(
        &self,
        is_entered: impl Fn(StringId) -> bool,
        path: &str,
    ) -> Result<BehaviorTransition> {
        let &Self {
            from,
            to,
            when,
            after_sec,
            event,
        } = self;
        if from.is_empty() || to.is_empty() {
            bail!("{path}: From and To must name states");
        }
        if !is_entered(from) {
            bail!(
                "{path}.from: no transition leads to state '{from}', and it is not the initial state"
            );
        }
        if after_sec < 0.0 {
            bail!("{path}.after_sec: must not be negative");
        }
        let waits = matches!(when, ConditionName::NotSeenFor | ConditionName::TimeInState);
        if !waits && after_sec > 0.0 {
            bail!(
                "{path}.after_sec: only NotSeenFor and TimeInState wait, {} holds at once",
                when.name()
            );
        }
        let when = match when {
            ConditionName::Event => match event {
                Some(event) => BehaviorCondition::Event(event),
                None => bail!("{path}.event: an Event transition names its event"),
            },
            _ if event.is_some() => bail!("{path}.event: only an Event transition names an event"),
            ConditionName::SeesTarget => BehaviorCondition::SeesTarget,
            ConditionName::NotSeenFor => BehaviorCondition::NotSeenFor { after_sec },
            ConditionName::HearsNoise => BehaviorCondition::HearsNoise,
            ConditionName::Arrived => BehaviorCondition::Arrived,
            ConditionName::Unreachable => BehaviorCondition::Unreachable,
            ConditionName::TimeInState => BehaviorCondition::TimeInState { after_sec },
        };
        Ok(BehaviorTransition { from, to, when })
    }
}
