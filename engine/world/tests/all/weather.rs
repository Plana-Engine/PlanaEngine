use plana_core::angle::Degrees;
use plana_core::asset_path::PrefabPath;
use plana_core::json::Json;
use plana_platform::files::MemoryFiles;
use plana_world::components::{Environment, RUNTIME_WRITE};
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, TimePause};
use plana_world::weather::{Weather, WeatherRuntime, WeatherTuning, lightning_brightness};
use plana_world::world::World;
use plana_world::world::params::ResMut;
use std::rc::Rc;

const TICKS_PER_SEC: u32 = 60;

fn prefab(weather: &str) -> Weather {
    let name = format!("prefabs/weather/{weather}.prefab.json");
    let on_disk = format!("{}/../../content/{name}", env!("CARGO_MANIFEST_DIR"));
    let path = PrefabPath::from_text(format!("engine://{name}"));
    let files = MemoryFiles::default();
    files.set(
        path.as_str(),
        std::fs::read(on_disk).expect("a weather prefab"),
    );
    let mut world = World::new(1);
    plana_world::weather::register_types(&mut world);
    world.prefabs.files = Some(Rc::new(files));
    world.read_prefab_root(&path).expect("a weather")
}

struct Sky {
    world: World,
    systems: Scheduler,
    entity: EntityId,
}

impl Sky {
    fn new(weather: Weather) -> Self {
        let mut world = World::new(1);
        plana_world::weather::register_types(&mut world);
        world.set_resource(FixedTime::default());
        let mut systems = Scheduler::default();
        plana_world::weather::add_systems(&mut systems);
        systems.build().expect("a schedule");
        let entity = world.spawn("Weather");
        world.insert(entity, weather);
        let mut sky = Self {
            world,
            systems,
            entity,
        };
        sky.step(1);
        sky
    }
    fn step(&mut self, ticks: u32) {
        for _ in 0..ticks {
            self.edit_time(|time| time.tick += 1);
            self.systems
                .run_stage(SystemStage::Gameplay, &mut self.world)
                .expect("a run");
        }
    }
    fn step_sec(&mut self, sec: u32) {
        self.step(sec * TICKS_PER_SEC);
    }
    fn edit_time(&mut self, edit: impl FnOnce(&mut FixedTime)) {
        edit(
            &mut self
                .world
                .split_with::<_, ResMut<FixedTime>>(&RUNTIME_WRITE),
        );
    }
    fn turn_to(&mut self, weather: Weather, change_sec: f32) {
        self.world.insert(
            self.entity,
            Weather {
                change_sec,
                ..weather
            },
        );
    }
    fn edit(&mut self) -> &mut Weather {
        self.world
            .get_mut::<Weather>(self.entity)
            .expect("the weather")
    }
    fn now(&self) -> &WeatherRuntime {
        self.world.expect(self.entity)
    }
}

#[track_caller]
fn near(value: f32, expected: f32, margin: f32) {
    assert!(
        (value - expected).abs() <= margin,
        "{value} is not near {expected}"
    );
}

#[test]
fn a_scene_starts_in_the_middle_of_its_weather() {
    let rainy = Sky::new(prefab("rain"));
    let now = rainy.now();
    assert_eq!(now.now.rain_per_hour_mm, prefab("rain").rain_per_hour_mm);
    assert_eq!(now.ground_wetness_ratio, 1.0);
    assert!(now.puddle_fill_ratio > 0.5);
    assert_eq!(now.snow_cover_ratio, 0.0);

    let snowy = Sky::new(prefab("snow"));
    assert_eq!(snowy.now().snow_cover_ratio, 1.0);
    assert_eq!(snowy.now().ground_wetness_ratio, 0.0);
}

#[test]
fn a_new_weather_comes_gradually_and_the_ground_follows_more_slowly() {
    let tuning = WeatherTuning::default();
    let rain = prefab("rain");
    let mut sky = Sky::new(prefab("clear"));
    sky.turn_to(rain.clone(), 10.0);
    sky.step_sec(5);
    near(
        sky.now().now.rain_per_hour_mm,
        0.5 * rain.rain_per_hour_mm,
        0.1,
    );
    assert!(sky.now().puddle_fill_ratio < 0.1);
    sky.step_sec(6);
    assert_eq!(sky.now().now.rain_per_hour_mm, rain.rain_per_hour_mm);
    assert_eq!(sky.now().now.cloud_cover_ratio, rain.cloud_cover_ratio);
    assert!(sky.now().puddle_fill_ratio < 0.2);
    sky.step_sec(tuning.puddle_fill_sec as u32);
    assert_eq!(sky.now().ground_wetness_ratio, 1.0);
    assert_eq!(sky.now().puddle_fill_ratio, 1.0);

    // Turning back in the middle of a change starts from what there is.
    sky.turn_to(prefab("clear"), 10.0);
    sky.step_sec(5);
    let easing = sky.now().now.rain_per_hour_mm;
    sky.turn_to(rain, 10.0);
    sky.step(1);
    near(sky.now().now.rain_per_hour_mm, easing, 0.05);

    sky.turn_to(prefab("clear"), 0.0);
    sky.step_sec(tuning.puddle_dry_sec as u32 + 1);
    assert_eq!(sky.now().now.rain_per_hour_mm, 0.0);
    assert_eq!(sky.now().ground_wetness_ratio, 0.0);
    assert_eq!(sky.now().puddle_fill_ratio, 0.0);
}

#[test]
fn any_value_changes_gradually_also_in_the_middle_of_a_change() {
    let rain = prefab("rain");
    let mut sky = Sky::new(rain.clone());
    sky.edit().change_sec = 10.0;
    sky.edit().snow_per_hour_mm = 2.0;
    sky.step_sec(5);
    near(sky.now().now.snow_per_hour_mm, 1.0, 0.01);
    assert_eq!(sky.now().now.rain_per_hour_mm, rain.rain_per_hour_mm);
    sky.edit().fog_density_per_m = 0.0;
    sky.step_sec(5);
    near(sky.now().now.snow_per_hour_mm, 1.5, 0.01);
    near(
        sky.now().now.fog_density_per_m,
        0.5 * rain.fog_density_per_m,
        1e-4,
    );
    sky.step(5 * TICKS_PER_SEC + 1);
    assert_eq!(sky.now().now.snow_per_hour_mm, 2.0);
    assert_eq!(sky.now().now.fog_density_per_m, 0.0);

    // Another time to change in does not start a finished change again.
    sky.edit().change_sec = 30.0;
    sky.step(1);
    assert_eq!(sky.now().change_left_sec, 0.0);

    // A game that moves a value itself is followed at once without a time to change in.
    sky.edit().change_sec = 0.0;
    sky.edit().wind_speed_mps = 7.0;
    sky.step(1);
    assert_eq!(sky.now().now.wind_speed_mps, 7.0);
}

#[test]
fn what_is_set_for_the_ground_comes_with_the_weather_and_stays() {
    let mut sky = Sky::new(prefab("rain"));
    let half_dry = Weather {
        change_sec: 10.0,
        puddle_fill_ratio: Some(0.5),
        ..prefab("clear")
    };
    let fill_before = sky.now().puddle_fill_ratio;
    sky.turn_to(half_dry.clone(), 10.0);
    sky.step_sec(5);
    near(
        sky.now().puddle_fill_ratio,
        f32::midpoint(fill_before, 0.5),
        0.02,
    );
    sky.step_sec(500);
    assert_eq!(sky.now().puddle_fill_ratio, 0.5);
    assert_eq!(sky.now().ground_wetness_ratio, 0.0);
    assert_eq!(sky.now().now, half_dry);
}

#[test]
fn the_street_after_the_rain_is_clear_weather_with_full_puddles_from_the_start() {
    let sky = Sky::new(Weather {
        puddle_fill_ratio: Some(1.0),
        ground_wetness_ratio: Some(1.0),
        ..prefab("clear")
    });
    assert_eq!(sky.now().puddle_fill_ratio, 1.0);
    assert_eq!(sky.now().ground_wetness_ratio, 1.0);
    assert_eq!(sky.now().now.rain_per_hour_mm, 0.0);
}

#[test]
fn a_weather_edited_while_tools_hold_the_time_shows_at_once() {
    let mut sky = Sky::new(prefab("clear"));
    sky.edit_time(|time| {
        time.pause = TimePause::ByTools;
        time.delta_sec = 0.0;
    });
    sky.turn_to(prefab("snow"), 10.0);
    sky.step(1);
    assert_eq!(sky.now().snow_cover_ratio, 1.0);
    assert_eq!(
        sky.now().now.snow_per_hour_mm,
        prefab("snow").snow_per_hour_mm
    );
}

#[test]
fn wind_comes_in_gusts_and_rain_in_spells_around_the_strength_of_the_weather() {
    let mut sky = Sky::new(prefab("storm"));
    near(sky.now().gust_scale, 1.0, 0.02);
    let (mut gusts, mut spells) = (Vec::new(), Vec::new());
    for _ in 0..300 * TICKS_PER_SEC {
        sky.step(1);
        let now = sky.now();
        gusts.push(now.gust_scale);
        spells.push(now.spell_scale);
        near(
            now.wind_velocity_mps.length(),
            now.now.wind_speed_mps * now.gust_scale,
            1e-3,
        );
    }
    let weakest = |values: &[f32]| values.iter().copied().fold(1.0, f32::min);
    let strongest = |values: &[f32]| values.iter().copied().fold(1.0, f32::max);
    near(gusts.iter().sum::<f32>() / gusts.len() as f32, 1.0, 0.1);
    assert!(weakest(&gusts) < 0.75);
    assert!((1.35..2.0).contains(&strongest(&gusts)));
    assert!(weakest(&spells) < 0.75);
    assert!(strongest(&spells) > 1.3);
    assert!(gusts.windows(2).all(|two| (two[1] - two[0]).abs() < 0.05));
}

#[test]
fn it_blows_where_the_wind_of_the_environment_blows_as_unevenly() {
    let mut sky = Sky::new(prefab("storm"));
    assert!(sky.now().wind_velocity_mps.z < -1.0);

    let environment = sky.world.spawn("Sky");
    sky.world.insert(
        environment,
        Environment {
            wind_yaw_deg: Degrees(-90.0),
            wind_gust_strength: 0.0,
            ..Environment::default()
        },
    );
    sky.step_sec(10);
    let now = sky.now();
    near(now.wind_velocity_mps.x, now.now.wind_speed_mps, 1e-3);
    near(now.wind_velocity_mps.z, 0.0, 1e-3);
    assert!(now.cloud_velocity_mps.x > now.now.wind_speed_mps);
}

#[test]
fn clouds_drift_on_a_calm_day_faster_in_wind_and_do_not_jump_at_the_start() {
    let drift_in_one_sec = |sky: &mut Sky| {
        let before = sky.now().cloud_travel_m.z;
        sky.step_sec(1);
        before - sky.now().cloud_travel_m.z
    };
    let mut sky = Sky::new(prefab("clear"));
    let calm_m = drift_in_one_sec(&mut sky);
    assert!(calm_m > 1.0);
    assert!((-100.0..0.0).contains(&sky.now().cloud_travel_m.z));
    sky.turn_to(prefab("storm"), 0.0);
    sky.step(1);
    assert!(drift_in_one_sec(&mut sky) > calm_m + 1.0);
}

#[test]
fn a_storm_has_lightning_flashing_for_less_than_a_second() {
    let mut sky = Sky::new(prefab("storm"));
    let mut flashes = 0;
    for _ in 0..120 * TICKS_PER_SEC {
        sky.step(1);
        let now = sky.now();
        flashes += u32::from(now.lightning_age_sec == 0.0);
        if now.lightning_age_sec > 1.0 {
            let brightness = lightning_brightness(now.lightning_age_sec, now.lightning_seed);
            assert_eq!(brightness, 0.0);
        }
    }
    assert!((4..=25).contains(&flashes), "{flashes} flashes");
    for seed in 0..64 {
        assert_eq!(lightning_brightness(0.0, seed), 1.0);
        assert_eq!(lightning_brightness(1.0, seed), 0.0);
    }
}

#[test]
fn it_comes_back_the_same_from_a_snapshot() {
    let mut sky = Sky::new(prefab("storm"));
    sky.turn_to(prefab("snow"), 4.0);
    sky.step_sec(2);
    let saved = sky.world.capture_snapshot().expect("a snapshot");
    let state = |sky: &Sky| -> Json {
        plana_core::reflect::Reflect::to_json(sky.now(), plana_core::reflect::FieldFilter::All)
    };
    sky.step_sec(5);
    let seen = state(&sky);
    sky.world.restore_snapshot(&saved).expect("restored");
    assert_ne!(state(&sky), seen);
    sky.step_sec(5);
    assert_eq!(state(&sky), seen);
}
