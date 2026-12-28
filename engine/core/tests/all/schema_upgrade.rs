use plana_core::bail;
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::schema_upgrade::{
    SchemaUpgradeStep, current_schema_version, upgrade_schema_version,
};

use crate::parse;

const STEPS: [SchemaUpgradeStep; 2] = [
    |root| {
        let Some(name) = root.get("name").cloned() else {
            bail!("Name: missing")
        };
        root.set("title", name);
        root.remove("name");
        Ok(())
    },
    |root| {
        root.set("volume", 1.0);
        Ok(())
    },
];

#[test]
fn a_file_goes_through_the_steps_from_its_version_up_to_the_current_one() {
    assert_eq!(
        (current_schema_version(&STEPS), current_schema_version(&[])),
        (3, 1)
    );
    let current = parse(r#"{"schema_version": 3, "title": "slot", "volume": 1.0}"#);
    for text in [
        r#"{"schema_version": 1, "name": "slot"}"#,
        r#"{"schema_version": 2, "title": "slot"}"#,
        &current.to_compact_text(),
    ] {
        let mut file = parse(text);
        upgrade_schema_version(&mut file, &STEPS).unwrap();
        assert_eq!(file, current);
    }
}

#[test]
fn a_file_that_cannot_be_upgraded_stays_as_it_was() {
    let mut newer = json_object! { "schema_version": 4 };
    assert_eq!(
        upgrade_schema_version(&mut newer, &STEPS).unwrap_err().code,
        ErrorCode::Unsupported
    );
    for text in [
        r#"{"title": "slot"}"#,
        r#"{"schema_version": 0}"#,
        r#"{"schema_version": "1"}"#,
        r#"{"schema_version": 1.5}"#,
        "[]",
    ] {
        assert_eq!(
            upgrade_schema_version(&mut parse(text), &STEPS)
                .unwrap_err()
                .code,
            ErrorCode::InvalidData
        );
    }
    let mut broken: Json = json_object! { "schema_version": 1, "title": "slot" };
    let before = broken.clone();
    let error = upgrade_schema_version(&mut broken, &STEPS).unwrap_err();
    assert_eq!(
        (error.code, &*error.message),
        (
            ErrorCode::InvalidData,
            "schema_version 1 -> 2: Name: missing"
        )
    );
    assert_eq!(broken, before);
}
