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
        let Some(name) = root.find("Name").cloned() else {
            bail!("Name: missing")
        };
        root.set("Title", name);
        root.remove("Name");
        Ok(())
    },
    |root| {
        root.set("Volume", 1.0);
        Ok(())
    },
];

#[test]
fn a_file_goes_through_the_steps_from_its_version_up_to_the_current_one() {
    assert_eq!(
        (current_schema_version(&STEPS), current_schema_version(&[])),
        (3, 1)
    );
    let current = parse(r#"{"SchemaVersion": 3, "Title": "slot", "Volume": 1.0}"#);
    for text in [
        r#"{"SchemaVersion": 1, "Name": "slot"}"#,
        r#"{"SchemaVersion": 2, "Title": "slot"}"#,
        &current.to_compact_text(),
    ] {
        let mut file = parse(text);
        upgrade_schema_version(&mut file, &STEPS).unwrap();
        assert_eq!(file, current);
    }
}

#[test]
fn a_file_that_cannot_be_upgraded_stays_as_it_was() {
    let mut newer = json_object! { "SchemaVersion": 4 };
    assert_eq!(
        upgrade_schema_version(&mut newer, &STEPS).unwrap_err().code,
        ErrorCode::Unsupported
    );
    for text in [
        r#"{"Title": "slot"}"#,
        r#"{"SchemaVersion": 0}"#,
        r#"{"SchemaVersion": "1"}"#,
        r#"{"SchemaVersion": 1.5}"#,
        "[]",
    ] {
        assert_eq!(
            upgrade_schema_version(&mut parse(text), &STEPS)
                .unwrap_err()
                .code,
            ErrorCode::InvalidData
        );
    }
    let mut broken: Json = json_object! { "SchemaVersion": 1, "Title": "slot" };
    let before = broken.clone();
    let error = upgrade_schema_version(&mut broken, &STEPS).unwrap_err();
    assert_eq!(
        (error.code, &*error.message),
        (
            ErrorCode::InvalidData,
            "SchemaVersion 1 -> 2: Name: missing"
        )
    );
    assert_eq!(broken, before);
}
