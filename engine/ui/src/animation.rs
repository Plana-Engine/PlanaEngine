//! Moves and recolors nodes over time: transitions to a new look, and clips of keys.

use plana_core::math::{Vec4, mix};
use plana_world::query::Query;
use plana_world::world::params::Res;

use crate::components::{
    Panel, TextRuntime, UiAnimation, UiAnimationKey, UiAnimationPose, UiAnimationRun,
    UiAnimationRuntime, UiEasing, UiOpacity, UiTransform, UiTransition, UiTransitionRun,
    UiTransitionRuntime, UiTransitionValues,
};
use crate::resources::UiTime;
use crate::style::{UiBackground, UiStyles};

impl UiEasing {
    fn ease(self, progress: f32) -> f32 {
        let left = 1.0 - progress;
        match self {
            Self::Linear => progress,
            Self::EaseIn => progress * progress,
            Self::EaseOut => 1.0 - left * left,
            Self::EaseInOut if progress < 0.5 => 2.0 * progress * progress,
            Self::EaseInOut => 1.0 - 2.0 * left * left,
        }
    }
}

impl UiTransitionValues {
    fn blend(&self, to: &Self, alpha: f32) -> Self {
        Self {
            translation_pixels: mix(self.translation_pixels, to.translation_pixels, alpha),
            scale: mix(self.scale, to.scale, alpha),
            rotation: mix(self.rotation, to.rotation, alpha),
            opacity: mix(self.opacity, to.opacity, alpha),
            fill_color: mix(self.fill_color, to.fill_color, alpha),
            fill_end_color: mix(self.fill_end_color, to.fill_end_color, alpha),
            border_color: mix(self.border_color, to.border_color, alpha),
            text_color: mix(self.text_color, to.text_color, alpha),
        }
    }
}

/// A color that is not there fades out instead of turning black.
fn or_faded(color: Option<Vec4>, shown: Vec4) -> Vec4 {
    color.unwrap_or(Vec4::new(shown.x, shown.y, shown.z, 0.0))
}

type Transitioning = (
    &'static UiTransition,
    &'static mut UiTransitionRuntime,
    Option<&'static UiTransform>,
    Option<&'static UiOpacity>,
    Option<&'static Panel>,
    Option<&'static TextRuntime>,
);

pub(crate) fn run_transitions(
    mut nodes: Query<Transitioning>,
    styles: Res<UiStyles>,
    time: Res<UiTime>,
) {
    let now_sec = time.elapsed_sec;
    for (transition, state, transform, opacity, panel, text) in &mut nodes {
        let panel = panel.and_then(|panel| styles.panels.get(&panel.style));
        let background = panel.and_then(|panel| panel.background.as_ref());
        let text = text.and_then(|text| styles.texts.get(&text.style));
        let shown = state.run.map(|run| run.shown).unwrap_or_default();
        let transform = transform.copied().unwrap_or_default();
        let wanted = UiTransitionValues {
            translation_pixels: transform.translation_pixels,
            scale: transform.scale,
            rotation: transform.rotation,
            opacity: opacity.map_or(1.0, |opacity| opacity.value),
            fill_color: or_faded(background.map(|it| it.color), shown.fill_color),
            fill_end_color: or_faded(
                background.map(UiBackground::end_color),
                shown.fill_end_color,
            ),
            border_color: or_faded(panel.and_then(|it| it.border_color), shown.border_color),
            text_color: or_faded(text.map(|it| it.color), shown.text_color),
        };
        let run = state.run.get_or_insert(UiTransitionRun {
            from: wanted,
            to: wanted,
            shown: wanted,
            start_sec: now_sec,
        });
        if wanted != run.to {
            run.from = run.shown;
            run.to = wanted;
            run.start_sec = now_sec;
        }
        let progress = (now_sec - run.start_sec) / f64::from(transition.duration_sec);
        let alpha = transition.easing.ease((progress as f32).clamp(0.0, 1.0));
        run.shown = run.from.blend(&run.to, alpha);
    }
}

/// The two keys around a time, and how far it is from one to the other.
fn find_keys(keys: &[UiAnimationKey], time_sec: f64) -> Option<(usize, usize, f32)> {
    let last = keys.len().checked_sub(1)?;
    let after = keys
        .iter()
        .position(|key| time_sec < f64::from(key.time_sec))
        .unwrap_or(last + 1);
    if after == 0 || time_sec <= f64::from(keys[0].time_sec) {
        return Some((0, 0, 0.0));
    }
    if after > last {
        return Some((last, last, 0.0));
    }
    let from = &keys[after - 1];
    let start_sec = f64::from(from.time_sec);
    let progress = (time_sec - start_sec) / (f64::from(keys[after].time_sec) - start_sec);
    let alpha = from.easing.ease((progress as f32).clamp(0.0, 1.0));
    Some((after - 1, after, alpha))
}

/// A key without the color has that of the nearest key before it that has one, or else after it.
fn color_at(
    keys: &[UiAnimationKey],
    index: usize,
    color: impl Fn(&UiAnimationKey) -> Option<Vec4>,
) -> Option<Vec4> {
    let (until, after) = keys.split_at(index + 1);
    until.iter().rev().chain(after).find_map(color)
}

fn pose_clip(keys: &[UiAnimationKey], time_sec: f64) -> UiAnimationPose {
    let still = UiAnimationKey::default();
    let found = find_keys(keys, time_sec);
    let (from, to, alpha) = found.map_or((&still, &still, 0.0), |(from, to, alpha)| {
        (&keys[from], &keys[to], alpha)
    });
    let blend = |color: fn(&UiAnimationKey) -> Option<Vec4>| {
        let (from, to, alpha) = found?;
        Some(mix(
            color_at(keys, from, color)?,
            color_at(keys, to, color)?,
            alpha,
        ))
    };
    UiAnimationPose {
        translation_pixels: mix(from.translation_pixels, to.translation_pixels, alpha),
        scale: mix(from.scale, to.scale, alpha),
        rotation: mix(from.rotation, to.rotation, alpha),
        opacity: mix(from.opacity, to.opacity, alpha),
        fill_color: blend(|key| key.fill_color),
        border_color: blend(|key| key.border_color),
        text_color: blend(|key| key.text_color),
    }
}

pub(crate) fn play_clips(
    mut nodes: Query<(&UiAnimation, &mut UiAnimationRuntime)>,
    time: Res<UiTime>,
) {
    let now_sec = time.elapsed_sec;
    for (clip, state) in &mut nodes {
        let start_sec = match &state.run {
            Some(run) if run.replay_trigger == clip.replay_trigger => run.start_sec,
            Some(_) => Some(now_sec),
            None => clip.autoplay.then_some(now_sec),
        };
        let length_sec = clip.keys.last().map_or(0.0, |key| f64::from(key.time_sec));
        let time_sec = match start_sec.map(|start_sec| (now_sec - start_sec).max(0.0)) {
            None => length_sec,
            Some(elapsed_sec) if clip.r#loop && length_sec > 0.0 => elapsed_sec % length_sec,
            Some(elapsed_sec) => elapsed_sec,
        };
        state.run = Some(UiAnimationRun {
            start_sec,
            replay_trigger: clip.replay_trigger,
            pose: pose_clip(&clip.keys, time_sec),
        });
    }
}
