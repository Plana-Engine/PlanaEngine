//! Where the parts of a slider and of a scroll bar are.

use plana_core::math::Vec2;

use crate::components::NodeRuntime;
use crate::style::{UiScrollBarStyle, UiSliderStyle};

pub(crate) struct SliderTrack {
    pub min: Vec2,
    pub size: Vec2,
    /// Where the middle of the thumb is at the lowest value.
    pub travel_start: Vec2,
    pub travel_pixels: f32,
    pub thumb_size: Vec2,
}

impl SliderTrack {
    pub fn new(placed: &NodeRuntime, style: &UiSliderStyle, scale: f32) -> Self {
        let content = placed.inside_padding();
        let middle_y = content.min_pixels.y + content.size_pixels.y * 0.5;
        let thickness = style.track_thickness_pixels * scale;
        let thumb_size = style.thumb_size_pixels * scale;
        Self {
            min: Vec2::new(content.min_pixels.x, middle_y - thickness * 0.5),
            size: Vec2::new(content.size_pixels.x, thickness),
            travel_start: Vec2::new(content.min_pixels.x + thumb_size.x * 0.5, middle_y),
            travel_pixels: (content.size_pixels.x - thumb_size.x).max(0.0),
            thumb_size,
        }
    }
    pub fn thumb_x(&self, fraction: f32) -> f32 {
        self.travel_start.x + fraction * self.travel_pixels
    }
    pub fn fraction_at(&self, thumb_x: f32) -> f32 {
        if self.travel_pixels > 0.0 {
            ((thumb_x - self.travel_start.x) / self.travel_pixels).clamp(0.0, 1.0)
        } else {
            0.0
        }
    }
}

pub(crate) struct ScrollBar {
    pub track_min: Vec2,
    pub track_size: Vec2,
    pub thumb_min: Vec2,
    pub thumb_size: Vec2,
    pub travel_pixels: f32,
    pub reach_pixels: f32,
}

impl ScrollBar {
    /// `None` when everything is in view.
    pub fn new(placed: &NodeRuntime, style: &UiScrollBarStyle, scale: f32) -> Option<Self> {
        let view = placed.inside_border();
        let visible = view.size_pixels.y;
        let reach_pixels = placed.scroll_reach_pixels().y;
        if visible <= 0.0 || reach_pixels <= 0.5 {
            return None;
        }
        let width = style.width_pixels * scale;
        let in_proportion = visible * visible / placed.content_size_pixels.y;
        let thumb = in_proportion
            .max(style.min_thumb_pixels * scale)
            .min(visible);
        let travel_pixels = visible - thumb;
        let fraction = (placed.scroll_offset_pixels.y / reach_pixels).clamp(0.0, 1.0);
        let track_min = Vec2::new(view.max_pixels().x - width, view.min_pixels.y);
        Some(Self {
            track_min,
            track_size: Vec2::new(width, visible),
            thumb_min: track_min + Vec2::new(0.0, travel_pixels * fraction),
            thumb_size: Vec2::new(width, thumb),
            travel_pixels,
            reach_pixels,
        })
    }
    pub fn is_on_track(&self, point: Vec2) -> bool {
        let offset = point - self.track_min;
        (0.0..=self.track_size.x).contains(&offset.x)
            && (0.0..=self.track_size.y).contains(&offset.y)
    }
}
