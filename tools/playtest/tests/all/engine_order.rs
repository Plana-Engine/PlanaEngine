use plana_playtest::system_order::check_engine_order;

#[test]
fn the_system_order_of_the_engine_is_the_reviewed_one() {
    check_engine_order(concat!(
        env!("CARGO_MANIFEST_DIR"),
        "/tests/engine_system_order.txt"
    ));
}
