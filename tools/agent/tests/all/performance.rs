use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

#[test]
fn the_slowest_systems_are_listed_until_measuring_starts_again() {
    let mut engine = TestEngine::new();
    engine
        .call("sim_step", json_object! { "Frames": 3 })
        .unwrap();
    let mut inspect = |params| engine.call("perf_inspect", params);
    let count = |told: Json| told.get("SystemsMs").elements().len();
    assert_eq!(count(inspect(Json::object()).unwrap()), 5);
    assert_eq!(count(inspect(json_object! { "MaxSystems": 2 }).unwrap()), 2);
    assert!(count(inspect(json_object! { "MaxSystems": 0 }).unwrap()) > 5);
    assert!(inspect(json_object! { "MaxSystems": "no" }).is_err());
    assert!(inspect(json_object! { "Anything": 1 }).is_err());

    engine.call("perf_reset", Json::object()).unwrap();
    let told = engine.call("perf_inspect", Json::object()).unwrap();
    let recent = told.get("FrameWallTimeMs").get("RecentFrames");
    assert_eq!(recent.as_u64(), Some(0));
}
