use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_world::components::Environment;

use crate::yard::{Yard, entity, scene};
use plana_core::json::Json;

const SKY: &str = "018f3a10-0000-4000-8000-0000000000c1";
const LIST: &str = "env_mixer_rows";

fn open_mixer(components: Json) -> Yard {
    let mut yard = Yard::with_scene(&scene(vec![entity(SKY, "sky", components)]));
    yard.click("tab_env_mixer");
    yard
}
fn sky_yaw_deg(yard: &Yard) -> f32 {
    let environment = yard.world().get::<Environment>(yard.find(SKY));
    environment.unwrap().sky_yaw_deg.0
}
fn read(yard: &Yard, component: &str) -> Option<Json> {
    let pool = yard.world().pool_by_name(component).unwrap();
    pool.read_json(yard.find(SKY), FieldFilter::Saved)
}

#[test]
fn the_look_is_edited_without_a_selection() {
    let mut yard = open_mixer(json_object! { "Environment": Json::object() });
    let start = sky_yaw_deg(&yard);
    yard.search_details("Sky Yaw");
    assert_eq!(yard.labels_in(LIST), ["Sky", "Sky Yaw"]);
    assert_eq!(yard.row_in(LIST, "Sky").note, "sky");
    yard.click_at(yard.place_in(LIST, "Sky Yaw", 0.5), &[]);
    let edited = sky_yaw_deg(&yard);
    // The slider spans the usual values, not every valid one.
    assert!((-180.0..start).contains(&edited), "{edited}");
    assert_eq!(yard.selected(), [""; 0]);
    // The same undoable step as one made in Details.
    assert_eq!(yard.commands.undo_stack().steps().len(), 1);
    yard.undo();
    assert!((sky_yaw_deg(&yard) - start).abs() < 1e-6);
}

#[test]
fn a_missing_part_of_the_look_goes_to_the_entity_it_belongs_to() {
    let mut yard = open_mixer(json_object! { "Environment": Json::object() });
    yard.search_details("Add Fog");
    assert_eq!(read(&yard, "Fog"), None);
    yard.click_at(yard.place_in(LIST, "+ Add Fog", 0.1), &[]);
    assert!(read(&yard, "Fog").is_some());
}

#[test]
fn a_group_of_fields_opens_and_closes() {
    let components = json_object! { "Environment": Json::object(), "Toon": Json::object() };
    let mut yard = open_mixer(components);
    let amount = |yard: &Yard| {
        let toon = read(yard, "Toon").unwrap();
        toon.get("Skin.FirstShadeAmountRatio").as_f64().unwrap()
    };
    let start = amount(&yard);
    yard.click_at(yard.place_in(LIST, "Sky", 0.2), &[]);
    assert!(!yard.labels_in(LIST).contains(&"Sky Yaw".to_owned()));
    yard.click_at(yard.place_in(LIST, "Skin", 0.2), &[]);
    yard.click_at(yard.place_in(LIST, "Advanced", 0.2), &[]);
    let field = yard.place_in(LIST, "First Shade Amount Ratio", 0.48);
    yard.click_at(field, &[]);
    assert!((amount(&yard) - start).abs() > 1e-6);

    yard.click_at(yard.place_in(LIST, "Skin", 0.2), &[]);
    assert!(!yard.labels_in(LIST).contains(&"Advanced".to_owned()));
}
