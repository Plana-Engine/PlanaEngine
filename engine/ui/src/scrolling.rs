//! Scrolls a node that is larger inside than it is.

use plana_core::math::Vec2;
use plana_world::entity::EntityId;
use plana_world::query::Query;

use crate::components::{NodeRuntime, ScrollPosition};
use crate::links::Links;
use crate::resources::UiScale;

impl UiScale {
    /// The factor to divide by.
    pub(crate) fn pixels_per_reference_pixel(&self) -> f32 {
        self.factor.max(0.001)
    }
}

pub(crate) fn scroll_by(
    scroll: &mut ScrollPosition,
    placed: &NodeRuntime,
    reference_pixels: f32,
    scale: &UiScale,
) {
    let reach = placed.scroll_reach_pixels().y / scale.pixels_per_reference_pixel();
    scroll.offset_pixels.y = (scroll.offset_pixels.y + reference_pixels).clamp(0.0, reach);
}

fn pixels_to_show(item: &NodeRuntime, view: &NodeRuntime) -> f32 {
    let shown = view.inside_border();
    let top = item.position_pixels.y;
    if top < shown.min_pixels.y || item.size_pixels.y > shown.size_pixels.y {
        return top - shown.min_pixels.y;
    }
    (top + item.size_pixels.y - shown.max_pixels().y).max(0.0)
}

/// Scrolls the nearest node around `entity` that scrolls down until `entity` shows.
pub(crate) fn scroll_into_view(
    entity: EntityId,
    links: &Links,
    placed: &Query<&NodeRuntime>,
    scrolls_down: impl Fn(EntityId) -> bool,
    scrolls: &mut Query<(EntityId, &mut ScrollPosition)>,
    scale: &UiScale,
) {
    let around = links
        .ancestry(entity)
        .skip(1)
        .find(|at| scrolls.contains(*at) && placed.contains(*at) && scrolls_down(*at));
    if let Some(around) = around
        && let (Some(item), Some(view)) = (placed.get(entity), placed.get(around))
        && let Some((_, scroll)) = scrolls.get_mut(around)
    {
        let pixels = pixels_to_show(item, view);
        let reference_pixels = pixels / scale.pixels_per_reference_pixel();
        scroll_by(scroll, view, reference_pixels, scale);
    }
}

/// Whether the pointer is on the part of the node that its parents let show.
pub(crate) fn is_under(placed: &NodeRuntime, point: Vec2) -> bool {
    let min = placed.position_pixels.max(placed.clip_min_pixels);
    let max = (placed.position_pixels + placed.size_pixels).min(placed.clip_max_pixels);
    (min.x..max.x).contains(&point.x) && (min.y..max.y).contains(&point.y)
}
