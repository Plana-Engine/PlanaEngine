//! Scrolls with the wheel, the scroll bars and the stick.

use plana_world::entity::EntityId;

use crate::components::{Node, NodeRuntime};
use crate::controls::ScrollBar;
use crate::scrolling::{find_scroller_around, scroll_by};

use super::{Controls, Focusing, HeldScrollBar, find_topmost};

const WHEEL_STEP_REFERENCE_PIXELS: f32 = 96.0;

const FULL_SCROLL_REFERENCE_PIXELS_PER_SEC: f32 = 1500.0;

impl Controls<'_> {
    fn scrolls_down(&self, entity: EntityId) -> bool {
        self.scrolls.contains(entity) && self.nodes.get(entity).is_some_and(Node::scrolls_down)
    }

    fn scroll_bar(&self, entity: EntityId) -> Option<ScrollBar> {
        let bar = self.scrolls.get(entity)?.1.bar?;
        let style = self.styles.scroll_bars.get(&bar)?;
        let scale = self.scale.pixels_per_reference_pixel();
        ScrollBar::new(self.node(entity)?, style, scale)
    }

    /// The nearest node around `entity` that scrolls down.
    pub(super) fn scroller_around(&self, entity: EntityId) -> Option<EntityId> {
        find_scroller_around(entity, &self.popups.links, |at| self.scrolls_down(at))
    }
}

impl Focusing<'_> {
    /// The highest node that scrolls down and matches, unless the pointed button covers it.
    fn find_scroller(
        &self,
        pointed: Option<EntityId>,
        matches: impl Fn(EntityId, &NodeRuntime) -> bool,
    ) -> Option<EntityId> {
        let ui = &self.ui;
        let scrollers = ui.scrolls.iter();
        let scrollers = scrollers.filter_map(|(entity, _)| Some((entity, ui.node(entity)?)));
        let scroller = find_topmost(scrollers.filter(|(entity, placed)| {
            placed.is_visible()
                && ui.scrolls_down(*entity)
                && self.is_reachable(*entity)
                && matches(*entity, placed)
        }))?;
        let is_covered = pointed.is_some_and(|pointed| {
            let height = |entity| ui.node(entity).map(|placed| placed.stack_index);
            height(pointed) >= height(scroller) && !ui.popups.links.is_within(pointed, scroller)
        });
        (!is_covered).then_some(scroller)
    }

    pub(super) fn scroll_by_wheel(&mut self, pointed: Option<EntityId>) {
        let steps = self.ui.input.wheel_steps;
        let Some(pointer_pixels) = self.ui.input.pointer_pixels.filter(|_| steps != 0.0) else {
            return;
        };
        let scroller = self.find_scroller(pointed, |_, placed| placed.is_under(pointer_pixels));
        let ui = &mut self.ui;
        if let Some(scroller) = scroller
            && let Some(placed) = ui.placed.get(scroller)
            && let Some((_, scroll)) = ui.scrolls.get_mut(scroller)
        {
            scroll_by(
                scroll,
                placed,
                -steps * WHEEL_STEP_REFERENCE_PIXELS,
                &ui.scale,
            );
            ui.result.wheel_used = true;
        }
    }

    pub(super) fn press_scroll_bar(&mut self, pointed: Option<EntityId>) -> Option<()> {
        let pointer_pixels = self.ui.input.pointer_pixels?;
        let node = self.find_scroller(pointed, |entity, _| {
            let bar = self.ui.scroll_bar(entity);
            bar.is_some_and(|bar| bar.is_on_track(self.ui.pointer_on(entity, pointer_pixels)))
        })?;
        let bar = self.ui.scroll_bar(node)?;
        let on_thumb = self.ui.pointer_on(node, pointer_pixels).y - bar.thumb_min.y;
        let hits_thumb = (0.0..=bar.thumb_size.y).contains(&on_thumb);
        self.ui.scroll_bar_drag.0 = Some(HeldScrollBar {
            node: self.ui.popups.links.entities.make_ref(node),
            grab_pixels: if hits_thumb {
                on_thumb
            } else {
                bar.thumb_size.y * 0.5
            },
        });
        self.ui.set_focus(None);
        Some(())
    }

    /// Returns whether a scroll bar is or was held in this frame.
    pub(super) fn follow_scroll_bar(&mut self) -> bool {
        let ui = &mut self.ui;
        let Some(drag) = ui.scroll_bar_drag.0 else {
            return false;
        };
        let Some(node) = ui.popups.links.entities.resolve(&drag.node) else {
            return false;
        };
        if !ui.input.pointer_down {
            ui.scroll_bar_drag.0 = None;
            return true;
        }
        if let Some(bar) = ui.scroll_bar(node)
            && let Some(pointer_pixels) = ui.input.pointer_pixels
            && let pointer = ui.pointer_on(node, pointer_pixels)
            && let Some((_, scroll)) = ui.scrolls.get_mut(node)
        {
            let thumb_top = pointer.y - drag.grab_pixels - bar.track_min.y;
            let fraction = if bar.travel_pixels > 0.0 {
                (thumb_top / bar.travel_pixels).clamp(0.0, 1.0)
            } else {
                0.0
            };
            scroll.offset_pixels.y =
                fraction * bar.reach_pixels / ui.scale.pixels_per_reference_pixel();
        }
        true
    }

    /// Scrolls what the focus is in, or else the highest text or list on the screen.
    pub(super) fn scroll_without_pointer(&mut self, focused: Option<EntityId>) {
        let speed = self.ui.input.scroll_speed;
        if speed == 0.0 {
            return;
        }
        let can_scroll = |placed: &NodeRuntime| placed.scroll_reach_pixels().y > 0.0;
        let around = focused.and_then(|focused| self.ui.scroller_around(focused));
        let around = around.filter(|around| self.ui.node(*around).is_some_and(can_scroll));
        let scroller = around.or_else(|| self.find_scroller(None, |_, placed| can_scroll(placed)));
        let ui = &mut self.ui;
        if let Some(scroller) = scroller
            && let Some(placed) = ui.placed.get(scroller)
            && let Some((_, scroll)) = ui.scrolls.get_mut(scroller)
        {
            let pixels = speed * FULL_SCROLL_REFERENCE_PIXELS_PER_SEC * ui.time.delta_sec as f32;
            scroll_by(scroll, placed, pixels, &ui.scale);
            ui.result.navigation_used = true;
        }
    }
}
