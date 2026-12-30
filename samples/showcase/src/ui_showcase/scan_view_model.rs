//! The ViewModel of the scanner, a heads-up display over the running game: what its button does and the values that are
//! shown. The Model is `scan`.

use plana_core::angle::Radians;
use plana_core::math::{Vec2, WorldPosition};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::{percent, percent_number, pixels};
use plana_world::components::{Projection, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, ViewModel};

use super::scan::{PAGE, Scan, ScanTarget, Scanner, update_scan};
use super::scan_camera::ScanCamera;
use super::ui_pages::UiPages;

/// The compass tape in content/ui/ui_showcase/scan_hud.ui.json has this many pixels for each degree.
const TAPE_PIXELS_PER_DEG: f32 = 8.0;
const FRAME_HEIGHT_PIXELS: f32 = 1080.0;

/// What the buttons of the scanner ask for.
#[derive(Clone, Debug, UiActions)]
pub enum ScanAction {
    TakeHit,
}

fn use_scan_buttons(
    actions: Actions<ScanAction>,
    pages: Res<UiPages>,
    scanners: Query<&Scanner>,
    mut scan: ResMut<Scan>,
) {
    let Some(scanner) = scanners.first().filter(|_| pages.shows(PAGE)) else {
        return;
    };
    for ScanAction::TakeHit in actions.iter() {
        scan.take_hits(scanner, 1);
    }
}

/// UI showcase: a thing the scanner names, as the screen shows it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ScanTargetItem {
    pub name_key: String,
    pub distance: String,
    pub position: WorldPosition,
    /// A Node length
    pub frame_size: String,
    /// Half of it, to the left and up
    pub frame_offset: String,
    pub locked: bool,
}

/// UI showcase: the things in view that can be scanned
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ScanTargetsViewModel {
    pub targets: Vec<ScanTargetItem>,
}

/// UI showcase: the thing in the middle and how far it is read
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ScanLockViewModel {
    pub locking: bool,
    /// The thing was in the middle long enough to be read
    pub known: bool,
    pub name_key: String,
    pub note_key: String,
    pub fill: String,
}

/// UI showcase: where the camera looks
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct CompassViewModel {
    pub heading: String,
    pub tape_offset: Vec2,
}

/// UI showcase: the shield
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ShieldViewModel {
    pub fill: String,
    pub percent: String,
    pub low: bool,
    /// Goes up with every hit, to shake the screen
    pub hits: u32,
}

fn target_item(
    target: &ScanTarget,
    place: &Transform,
    (lens, eye): (&Projection, &Transform),
    scan: &Scan,
) -> ScanTargetItem {
    let position = target.middle(place);
    let distance_m = position.offset_from(eye.position).as_vec3().length();
    let half_fov = Radians::from(lens.fov_y_deg).0 * 0.5;
    let view_height_m = 2.0 * distance_m * half_fov.tan();
    let frame_pixels = if view_height_m > 0.0 {
        target.size_m / view_height_m * FRAME_HEIGHT_PIXELS
    } else {
        0.0
    };
    ScanTargetItem {
        name_key: format!("item.{}", target.kind),
        distance: format!("{distance_m:.2}"),
        position,
        frame_size: pixels(frame_pixels.round()),
        frame_offset: pixels((frame_pixels * -0.5).round()),
        locked: scan.locking && scan.locked == Some(target.kind),
    }
}

fn scan_targets_view_model(
    targets: Query<(&ScanTarget, &Transform)>,
    cameras: Query<(&Scanner, &Projection, &Transform)>,
    scan: Res<Scan>,
) -> ScanTargetsViewModel {
    let Some((_, lens, eye)) = cameras.first() else {
        return ScanTargetsViewModel::default();
    };
    let mut targets: Vec<_> = targets.iter().collect();
    targets.sort_by_key(|(target, _)| target.kind.text());
    let items = targets
        .iter()
        .map(|(target, place)| target_item(target, place, (lens, eye), &scan));
    ScanTargetsViewModel {
        targets: items.collect(),
    }
}

fn scan_lock_view_model(scanners: Query<&Scanner>, scan: Res<Scan>) -> ScanLockViewModel {
    let Some(scanner) = scanners.first() else {
        return ScanLockViewModel::default();
    };
    let read_part = if scanner.lock_sec > 0.0 {
        scan.lock_sec / scanner.lock_sec
    } else {
        1.0
    };
    let known = scan.locking && read_part >= 1.0;
    let name_key = scan.locked.map(|kind| format!("item.{kind}"));
    let name_key = name_key.unwrap_or_default();
    ScanLockViewModel {
        locking: scan.locking,
        known,
        note_key: if known {
            format!("{name_key}.note")
        } else {
            "scan.reading".into()
        },
        name_key,
        fill: percent(read_part),
    }
}

fn compass_view_model(cameras: Query<&ScanCamera>) -> CompassViewModel {
    let Some(camera) = cameras.first() else {
        return CompassViewModel::default();
    };
    CompassViewModel {
        heading: format!("{:03.0}", (360.0 - camera.yaw.0) % 360.0),
        tape_offset: Vec2::new(camera.yaw.0 * TAPE_PIXELS_PER_DEG, 0.0),
    }
}

fn shield_view_model(scanners: Query<&Scanner>, scan: Res<Scan>) -> ShieldViewModel {
    let Some(scanner) = scanners.first() else {
        return ShieldViewModel::default();
    };
    ShieldViewModel {
        fill: percent(scan.shield),
        percent: percent_number(scan.shield),
        low: scan.shield <= scanner.low_shield,
        hits: scan.hits,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.ui_actions::<ScanAction>();
    types.view_model(scan_targets_view_model);
    types.view_model(scan_lock_view_model);
    types.view_model(compass_view_model);
    types.view_model(shield_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, use_scan_buttons)
        .after(update_scan);
}
