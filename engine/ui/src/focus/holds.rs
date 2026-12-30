//! What a button does while the pointer holds it: sliders, splitters and things that are dragged.

use plana_core::input::PointerShape;
use plana_core::math::Vec2;
use plana_core::ui_control::UiControlValue;
use plana_world::entity::EntityId;

use crate::components::{NodeRuntime, SplitterRuntime, UiFlexDirection, UiInteraction};
use crate::controls::SliderTrack;
use crate::resources::UiDirection;
use crate::values::UiLength;

use super::{Controls, HeldSource};

const DRAG_START_PIXELS: f32 = 4.0;

/// How far the pointer goes for the whole of an endless slider, however wide that is drawn.
const ENDLESS_TRAVEL_REFERENCE_PIXELS: f32 = 200.0;

/// What a splitter leaves of the node on its other side.
const SMALLEST_NEIGHBOR_REFERENCE_PIXELS: f32 = 160.0;

/// The way in which a splitter's nodes stand side by side.
#[derive(Clone, Copy)]
enum Axis {
    Across,
    Down,
}

impl Axis {
    fn of(self, value: Vec2) -> f32 {
        match self {
            Self::Across => value.x,
            Self::Down => value.y,
        }
    }
}

impl Controls<'_> {
    fn slider_track(&self, entity: EntityId) -> Option<SliderTrack> {
        let style = self.styles.sliders.get(&self.sliders.get(entity)?.style)?;
        Some(SliderTrack::new(
            self.node(entity)?,
            style,
            self.scale.factor,
        ))
    }

    fn set_slider_value(&mut self, entity: EntityId, asked: f32) -> bool {
        let Some(slider) = self.sliders.get_mut(entity) else {
            return false;
        };
        let next = slider.clamp(asked);
        if next == slider.value {
            return false;
        }
        slider.value = next;
        self.ask(entity, UiControlValue::Slider(next), String::new());
        true
    }

    pub(super) fn step_slider(&mut self, entity: EntityId, direction: UiDirection) -> bool {
        let Some(slider) = self.sliders.get(entity) else {
            return false;
        };
        let direction = match direction {
            UiDirection::Right => 1.0,
            UiDirection::Left => -1.0,
            UiDirection::Up | UiDirection::Down => return false,
        };
        let step = if slider.step > 0.0 {
            slider.step
        } else {
            (slider.max - slider.min) / 10.0
        };
        if self.set_slider_value(entity, slider.value + direction * step) {
            self.play_click(entity);
        }
        true
    }

    fn drag_slider(&mut self, entity: EntityId, pointer_pixels: Vec2) {
        let Some(slider) = self.sliders.get(entity) else {
            return;
        };
        let pointer_x = self.pointer_on(entity, pointer_pixels).x;
        let thumb_x = pointer_x - self.pointer.thumb_offset_pixels;
        let range = slider.max - slider.min;
        let asked = if slider.endless {
            let travel_pixels =
                ENDLESS_TRAVEL_REFERENCE_PIXELS * self.scale.pixels_per_reference_pixel();
            f32::midpoint(slider.min, slider.max) + thumb_x * range / travel_pixels
        } else if let Some(track) = self.slider_track(entity) {
            slider.min + track.fraction_at(thumb_x) * range
        } else {
            return;
        };
        self.set_slider_value(entity, asked);
    }

    /// Taken by its thumb, a slider moves only with the pointer; elsewhere the thumb jumps to it.
    fn take_slider(&mut self, entity: EntityId, pointer_pixels: Vec2) {
        let Some(slider) = self.sliders.get(entity) else {
            return;
        };
        let pointer_x = self.pointer_on(entity, pointer_pixels).x;
        let thumb = self.slider_track(entity).map(|track| {
            let offset = pointer_x - track.thumb_x(slider.fraction());
            (offset, 0.5 * track.thumb_size.x)
        });
        self.pointer.thumb_offset_pixels = if slider.endless {
            pointer_x
        } else {
            thumb.map_or(
                0.0,
                |(offset, reach)| {
                    if offset.abs() <= reach { offset } else { 0.0 }
                },
            )
        };
        self.play_click(entity);
    }

    fn splitter_axis(&self, splitter: EntityId) -> Axis {
        let parent = self.popups.links.parent_of(splitter);
        let direction = parent
            .and_then(|parent| self.nodes.get(parent))
            .map_or(UiFlexDirection::Row, |node| node.flex_direction);
        match direction {
            UiFlexDirection::Row | UiFlexDirection::RowReverse => Axis::Across,
            UiFlexDirection::Column | UiFlexDirection::ColumnReverse => Axis::Down,
        }
    }

    pub(super) fn pointer_shape_on(&self, entity: EntityId) -> PointerShape {
        if !self.splitters.contains(entity) {
            return PointerShape::Arrow;
        }
        match self.splitter_axis(entity) {
            Axis::Across => PointerShape::ResizeAcross,
            Axis::Down => PointerShape::ResizeDown,
        }
    }

    /// How much the node on the other side of the splitter can still give away.
    fn find_room_beside(&self, splitter: EntityId, own: f32, side: f32, axis: Axis) -> f32 {
        let siblings = match self.popups.links.parent_of(splitter) {
            Some(parent) => self.tree.children(parent),
            None => &self.tree.roots,
        };
        let away = |placed: &NodeRuntime| (axis.of(placed.position_pixels) - own) * side;
        let neighbor = siblings
            .iter()
            .filter(|sibling| **sibling != splitter)
            .filter_map(|sibling| self.node(*sibling))
            .filter(|placed| placed.shown && away(placed) > 0.0)
            .min_by(|a, b| away(a).total_cmp(&away(b)));
        neighbor.map_or(f32::MAX, |placed| {
            let size = axis.of(placed.size_pixels) / self.scale.pixels_per_reference_pixel();
            (size - SMALLEST_NEIGHBOR_REFERENCE_PIXELS).max(0.0)
        })
    }

    fn take_splitter(&mut self, entity: EntityId, pointer_pixels: Vec2) -> Option<()> {
        let splitter = self.splitters.get(entity)?;
        let target = self.popups.links.entities.resolve(&splitter.target)?;
        let axis = self.splitter_axis(entity);
        let placed = self.node(target)?;
        let own = axis.of(self.node(entity)?.position_pixels);
        // 1 when the target is before the splitter, so that it grows as the pointer goes on.
        let direction = if axis.of(placed.position_pixels) < own {
            1.0
        } else {
            -1.0
        };
        let size = axis.of(placed.size_pixels) / self.scale.pixels_per_reference_pixel();
        let room = self.find_room_beside(entity, own, direction, axis);
        *self.splitter_states.get_mut(entity)? = SplitterRuntime {
            dragging: true,
            start_pointer_pixels: axis.of(self.pointer_on(entity, pointer_pixels)),
            start_size_reference_pixels: size,
            largest_reference_pixels: size + room,
            direction,
        };
        Some(())
    }

    fn drag_splitter(&mut self, entity: EntityId, pointer_pixels: Vec2) -> Option<()> {
        let splitter = self.splitters.get(entity)?;
        let drag = self.splitter_states.get(entity).filter(|it| it.dragging)?;
        let target = self.popups.links.entities.resolve(&splitter.target)?;
        let axis = self.splitter_axis(entity);
        let pointer = axis.of(self.pointer_on(entity, pointer_pixels));
        let moved_pixels = pointer - drag.start_pointer_pixels;
        let moved = drag.direction * moved_pixels / self.scale.pixels_per_reference_pixel();
        let size = (drag.start_size_reference_pixels + moved)
            .min(drag.largest_reference_pixels)
            .max(splitter.min_pixels);
        let target = self.nodes.get_mut(target)?;
        match axis {
            Axis::Across => target.width = UiLength::Px(size),
            Axis::Down => target.height = UiLength::Px(size),
        }
        Some(())
    }

    pub(super) fn start_hold(&mut self, held: EntityId, pointer_pixels: Vec2) {
        self.take_slider(held, pointer_pixels);
        self.take_splitter(held, pointer_pixels);
        if self.drag_sources.contains(held) {
            self.drag.0 = Some(HeldSource {
                source: self.popups.links.entities.make_ref(held),
                start_pixels: pointer_pixels,
                is_dragged: false,
            });
        }
    }

    pub(super) fn follow_hold(&mut self, held: EntityId, pointer_pixels: Vec2) {
        self.drag_slider(held, pointer_pixels);
        self.drag_splitter(held, pointer_pixels);
        if let Some(drag) = &mut self.drag.0
            && self.popups.links.entities.resolve(&drag.source) == Some(held)
            && (pointer_pixels - drag.start_pixels).length() >= DRAG_START_PIXELS
        {
            drag.is_dragged = true;
        }
    }

    /// Lets go of what is held, without a click or a drop. Returns whether it was being dragged.
    pub(super) fn stop_hold(&mut self, held: EntityId) -> bool {
        if let Some(drag) = self.splitter_states.get_mut(held) {
            drag.dragging = false;
        }
        self.drag.0.take().is_some_and(|drag| {
            drag.is_dragged && self.popups.links.entities.resolve(&drag.source) == Some(held)
        })
    }

    pub(super) fn find_held(&mut self) -> Option<EntityId> {
        let mut interactions = self.interactions.iter();
        let (held, _) = interactions.find(|(_, state)| state.value == UiInteraction::Pressed)?;
        if self.is_enabled(held) {
            return Some(held);
        }
        self.stop_hold(held);
        None
    }
}
