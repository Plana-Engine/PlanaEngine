//! Plays the videos that the UI shows. The sound of a video is its clock, so that the picture stays with it.

use std::collections::BTreeMap;

use crate::video::{VideoClip, VideoDecoder, VideoPicture};
use log::warn;
use plana_audio::{AudioEngine, Sound, SoundCategory, StreamHandle};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::files::Files;
use plana_ui::UiShownVideo;
use plana_ui::resources::UiRequestedAction;
use plana_world::entity::EntityId;

use super::Runtime;
use crate::sounds::Audio;

const MICROSECONDS_PER_SEC: u64 = 1_000_000;

/// The picture that a video of the UI is at.
#[derive(Clone, Copy, Debug)]
pub struct ShownPicture<'a> {
    pub node: EntityId,
    /// Its content path.
    pub video: &'a str,
    pub picture: &'a VideoPicture,
    /// Goes up with every new picture of the node.
    pub revision: u64,
}

#[derive(Default)]
pub(super) struct UiVideos {
    videos: BTreeMap<EntityId, Video>,
}

struct Video {
    path: String,
    /// `None` when it does not play, which is logged once.
    playing: Option<Playing>,
}

struct Playing {
    decoder: VideoDecoder,
    sound: StreamHandle,
    sound_frame: u64,
    has_ended: bool,
    picture_revision: u64,
}

impl Playing {
    fn start(bytes: &[u8], shown: &UiShownVideo, engine: &mut AudioEngine) -> Result<Self> {
        let mut clip = VideoClip::parse(bytes)?;
        let sound = Sound::parse(std::mem::take(&mut clip.sound))?;
        let decoder = VideoDecoder::new(clip)?;
        let sound = engine.open_stream(&sound.into(), SoundCategory::Effects, &shown.video)?;
        engine.set_stream_looping(sound, shown.r#loop);
        engine.play(sound, 0);
        Ok(Self {
            decoder,
            sound,
            sound_frame: 0,
            has_ended: false,
            picture_revision: 0,
        })
    }

    /// Goes on to the picture that belongs to what is heard now, and says whether the video has just ended.
    fn follow_sound(&mut self, is_looping: bool, engine: &AudioEngine) -> Result<bool> {
        let frame = engine.stream_cursor_frames(self.sound);
        if std::mem::replace(&mut self.sound_frame, frame) > frame {
            self.decoder.restart();
        }
        let ends = !is_looping && !self.has_ended && engine.is_at_end(self.sound);
        self.has_ended |= ends;
        let time_us = if self.has_ended {
            self.decoder.clip().header.duration_us
        } else {
            frame * MICROSECONDS_PER_SEC / u64::from(AUDIO_SAMPLE_RATE_HZ)
        };
        if self.decoder.advance_to(time_us)? {
            self.picture_revision += 1;
        }
        Ok(ends)
    }
}

impl Video {
    fn new(shown: &UiShownVideo, bytes: Result<Vec<u8>>, engine: &mut AudioEngine) -> Self {
        let playing = bytes.and_then(|bytes| Playing::start(&bytes, shown, engine));
        let mut video = Self {
            path: shown.video.clone(),
            playing: None,
        };
        video.playing = playing.inspect_err(|error| video.warn(error)).ok();
        video
    }

    fn warn(&self, error: &Error) {
        warn!("Video '{}' does not play: {}", self.path, error.message);
    }

    fn follow_sound(&mut self, is_looping: bool, engine: &mut AudioEngine) -> bool {
        let playing = self.playing.as_mut();
        let followed = playing.map(|playing| playing.follow_sound(is_looping, engine));
        followed.is_some_and(|followed| {
            followed.unwrap_or_else(|error| {
                self.warn(&error);
                self.stop(engine);
                false
            })
        })
    }

    fn stop(&mut self, engine: &mut AudioEngine) {
        if let Some(playing) = self.playing.take() {
            engine.close_stream(playing.sound);
        }
    }
}

impl UiVideos {
    /// Plays these videos on and stops all others. Returns the nodes whose video has just ended.
    fn play(
        &mut self,
        shown: &[UiShownVideo],
        engine: &mut AudioEngine,
        read: impl Fn(&str) -> Result<Vec<u8>>,
    ) -> Vec<EntityId> {
        self.videos.retain(|node, video| {
            let is_shown = |shown: &UiShownVideo| shown.node == *node && shown.video == video.path;
            let goes_on = shown.iter().any(is_shown);
            if !goes_on {
                video.stop(engine);
            }
            goes_on
        });
        let mut ended = Vec::new();
        for shown in shown {
            let video = self
                .videos
                .entry(shown.node)
                .or_insert_with(|| Video::new(shown, read(&shown.video), engine));
            if video.follow_sound(shown.r#loop, engine) {
                ended.push(shown.node);
            }
        }
        ended
    }

    fn stop_all(&mut self, engine: &mut AudioEngine) {
        for mut video in std::mem::take(&mut self.videos).into_values() {
            video.stop(engine);
        }
    }

    pub fn pictures(&self) -> impl Iterator<Item = ShownPicture<'_>> {
        self.videos.iter().filter_map(|(node, video)| {
            let playing = video.playing.as_ref()?;
            Some(ShownPicture {
                node: *node,
                video: &video.path,
                picture: playing.decoder.picture()?,
                revision: playing.picture_revision,
            })
        })
    }
}

impl Runtime {
    /// The pictures of the videos that the UI shows.
    pub fn ui_video_pictures(&self) -> impl Iterator<Item = ShownPicture<'_>> {
        self.ui.videos.pictures()
    }

    /// Nobody sees the UI, so its videos are not heard either.
    pub(super) fn stop_ui_videos(&mut self) {
        if let Some(audio) = self.world.service_mut::<Audio>() {
            self.ui.videos.stop_all(&mut audio.engine);
        }
    }

    pub(super) fn play_ui_videos(&mut self) {
        let Some(audio) = self.world.service_mut::<Audio>() else {
            return;
        };
        let read = |path: &str| {
            let cooked = self
                .assets
                .cooked_path(path)
                .ok_or_else(|| Error::new(ErrorCode::NotFound, "no cooked video has this path"))?;
            self.files.read(&cooked)
        };
        let shown = self.ui.world.shown_videos();
        let ended = self.ui.videos.play(shown, &mut audio.engine, read);
        let actions: Vec<_> = shown
            .iter()
            .filter(|video| ended.contains(&video.node))
            .filter_map(|video| video.finished_action)
            .collect();
        for action in actions {
            self.send_ui_action(UiRequestedAction {
                action,
                ..UiRequestedAction::default()
            });
        }
    }
}
