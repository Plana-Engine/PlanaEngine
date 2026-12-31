use plana_core::json::Json;
use plana_core::json_object;

use crate::engine::TestEngine;

#[test]
fn the_slowest_systems_are_listed_until_measuring_starts_again() {
    let mut engine = TestEngine::new();
    engine.call("perf_reset", Json::object()).unwrap();
    engine
        .call("sim_step", json_object! { "frames": 3 })
        .unwrap();
    let mut inspect = |params| engine.call("perf_inspect", params);
    let count = |told: Json| told["systems_ms"].elements().len();
    assert_eq!(count(inspect(Json::object()).unwrap()), 5);
    assert_eq!(
        count(inspect(json_object! { "max_systems": 2 }).unwrap()),
        2
    );
    assert!(count(inspect(json_object! { "max_systems": 0 }).unwrap()) > 5);
    assert!(inspect(json_object! { "max_systems": "no" }).is_err());
    assert!(inspect(json_object! { "anything": 1 }).is_err());

    engine.call("perf_reset", Json::object()).unwrap();
    let told = engine.call("perf_inspect", Json::object()).unwrap();
    let recent = &told["frame_wall_time_ms"]["recent_frames"];
    assert_eq!(recent.as_u64(), Some(0));
}
