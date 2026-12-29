//! Where the arrow keys and a gamepad go from a button, by how the buttons look on the screen.

use plana_core::math::Vec2;
use plana_world::Resource;
use plana_world::entity::EntityId;

use crate::UiKey;
use crate::components::NodeArea;
use crate::resources::{UiDirection, UiInput};

const REPEAT_DELAY_SEC: f64 = 0.4;
const REPEAT_INTERVAL_SEC: f64 = 0.1;
/// Places closer than this are the same one.
const SAME_PLACE_PIXELS: f32 = 0.5;
/// How much farther a button seems that is not straight ahead, for each pixel that it is off.
const ASIDE_WEIGHT: f32 = 3.0;
/// Puts every button that is not straight ahead after all that are.
const NOT_IN_LINE_PIXELS: f32 = 1e6;
/// Decides between buttons that are all straight ahead.
const OFF_CENTER_WEIGHT: f32 = 0.1;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum MoveCause {
    Press,
    /// The direction is held.
    Repeat,
}

#[derive(Clone, Copy, Debug)]
struct HeldDirection {
    direction: UiDirection,
    next_repeat_sec: f64,
}

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub(crate) struct UiNavigation {
    held: Option<HeldDirection>,
    /// Where the focused button was drawn last, for when it disappears.
    pub focused_area: Option<NodeArea>,
}

impl UiNavigation {
    /// A direction held since before the menu took the input does not count.
    pub fn forget_held(&mut self) {
        self.held = None;
    }

    /// Where to go in this frame.
    pub fn follow_directions(
        &mut self,
        input: &UiInput,
        now_sec: f64,
    ) -> Option<(UiDirection, MoveCause)> {
        if let Some(direction) = input.pressed_direction {
            self.held = Some(HeldDirection {
                direction,
                next_repeat_sec: now_sec + REPEAT_DELAY_SEC,
            });
            return Some((direction, MoveCause::Press));
        }
        let still_held = self
            .held
            .filter(|held| input.held_direction == Some(held.direction));
        self.held = still_held;
        let held = self.held.as_mut()?;
        if now_sec < held.next_repeat_sec {
            return None;
        }
        held.next_repeat_sec = now_sec + REPEAT_INTERVAL_SEC;
        Some((held.direction, MoveCause::Repeat))
    }
}

struct Span {
    start: f32,
    end: f32,
}
impl Span {
    fn middle(&self) -> f32 {
        f32::midpoint(self.start, self.end)
    }
    /// Negative where the two overlap.
    fn gap_to(&self, other: &Self) -> f32 {
        (other.start - self.end).max(self.start - other.end)
    }
}

/// A box as someone sees it who looks into a direction.
struct Seen {
    ahead: Span,
    aside: Span,
}
impl Seen {
    fn new(area: &NodeArea, direction: UiDirection) -> Self {
        let (min, max) = (area.min_pixels, area.max_pixels());
        let span = |start, end| Span { start, end };
        let (across, down) = (span(min.x, max.x), span(min.y, max.y));
        let turned = |it: &Span| span(-it.end, -it.start);
        match direction {
            UiDirection::Up => Self {
                ahead: turned(&down),
                aside: across,
            },
            UiDirection::Down => Self {
                ahead: down,
                aside: across,
            },
            UiDirection::Left => Self {
                ahead: turned(&across),
                aside: down,
            },
            UiDirection::Right => Self {
                ahead: across,
                aside: down,
            },
        }
    }
    fn is_in_line_with(&self, other: &Self) -> bool {
        self.aside.gap_to(&other.aside) < 0.0
    }

    /// `None` when `other` is not ahead. What is more aside than ahead is reached by the other two directions.
    fn distance_to(&self, other: &Self) -> Option<f32> {
        if other.ahead.middle() <= self.ahead.middle() + SAME_PLACE_PIXELS {
            return None;
        }
        let gap = other.ahead.start - self.ahead.end;
        let off_center = (other.aside.middle() - self.aside.middle()).abs();
        let in_line = gap.max(0.0) + OFF_CENTER_WEIGHT * off_center;
        if self.is_in_line_with(other) {
            return Some(in_line);
        }
        let aside = self.aside.gap_to(&other.aside);
        let is_ahead = gap >= aside - SAME_PLACE_PIXELS;
        is_ahead.then_some(NOT_IN_LINE_PIXELS + in_line + ASIDE_WEIGHT * aside)
    }
}

fn pick_least(scores: impl Iterator<Item = (EntityId, f32)>) -> Option<EntityId> {
    let least = scores.min_by(|(_, a), (_, b)| a.total_cmp(b));
    least.map(|(entity, _)| entity)
}

pub(crate) fn find_nearest_ahead(
    from: &NodeArea,
    direction: UiDirection,
    others: impl Iterator<Item = (EntityId, NodeArea)>,
) -> Option<EntityId> {
    let from = Seen::new(from, direction);
    pick_least(others.filter_map(|(entity, area)| {
        let distance = from.distance_to(&Seen::new(&area, direction))?;
        Some((entity, distance))
    }))
}

/// The one at the other end of the same row or column.
pub(crate) fn find_farthest_behind(
    from: &NodeArea,
    direction: UiDirection,
    others: impl Iterator<Item = (EntityId, NodeArea)>,
) -> Option<EntityId> {
    let from = Seen::new(from, direction);
    pick_least(others.filter_map(|(entity, area)| {
        let seen = Seen::new(&area, direction);
        let is_behind = seen.ahead.middle() < from.ahead.middle() - SAME_PLACE_PIXELS;
        let off_center = (seen.aside.middle() - from.aside.middle()).abs();
        (is_behind && from.is_in_line_with(&seen))
            .then_some((entity, seen.ahead.middle() + OFF_CENTER_WEIGHT * off_center))
    }))
}

pub(crate) fn find_nearest(
    from: &NodeArea,
    others: impl Iterator<Item = (EntityId, NodeArea)>,
) -> Option<EntityId> {
    let middle = |area: &NodeArea| -> Vec2 { area.min_pixels + area.size_pixels * 0.5 };
    let from = middle(from);
    pick_least(others.map(|(entity, area)| (entity, middle(&area).distance_squared(from))))
}
