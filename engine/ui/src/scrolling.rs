//! Scrolls a node that is larger inside than it is.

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

/// The nearest node around `entity` that scrolls down, by whether a node does.
pub(crate) fn find_scroller_around(
    entity: EntityId,
    links: &Links,
    scrolls_down: impl Fn(EntityId) -> bool,
) -> Option<EntityId> {
    links.ancestry(entity).skip(1).find(|at| scrolls_down(*at))
}

/// Scrolls `scroller` until `entity`, which is in it, shows.
pub(crate) fn scroll_into_view(
    entity: EntityId,
    scroller: EntityId,
    placed: &Query<&NodeRuntime>,
    scrolls: &mut Query<(EntityId, &mut ScrollPosition)>,
    scale: &UiScale,
) {
    if let (Some(item), Some(view)) = (placed.get(entity), placed.get(scroller))
        && let Some((_, scroll)) = scrolls.get_mut(scroller)
    {
        let pixels = pixels_to_show(item, view);
        let reference_pixels = pixels / scale.pixels_per_reference_pixel();
        scroll_by(scroll, view, reference_pixels, scale);
    }
}
