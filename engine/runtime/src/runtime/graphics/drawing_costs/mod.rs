//! What each thing in the picture costs: the same moment is drawn again and again with it and without it.

mod search;
mod things;

use std::time::{Duration, Instant};

use plana_asset::asset_manager::AssetManager;
use plana_core::error::{Error, ErrorCode, Result};
use plana_render::Renderer;
use plana_render::scene::RenderScene;
use plana_render_extract::HistoryUse;
use plana_rhi::PassTime;

use self::search::{Stopwatch, find_most_expensive, median};
use self::things::{list_things, scene_without};
use super::super::Runtime;
use super::captures::no_renderer;

pub use self::search::DrawingCost;
pub use self::things::{DrawnKind, DrawnThing};

/// Things that were left out of the picture together.
#[derive(Clone, Debug)]
pub struct GroupCost {
    pub things: Vec<DrawnThing>,
    pub cost: DrawingCost,
}

#[derive(Clone, Debug)]
pub struct DrawingCosts {
    pub whole: DrawingCost,
    /// Smaller differences are not told from chance.
    pub least: DrawingCost,
    /// Everything of a kind together.
    pub kinds: Vec<GroupCost>,
    /// The most expensive first.
    pub things: Vec<(DrawnThing, DrawingCost)>,
    /// Those that there was no time left to split, the most expensive first.
    pub unsplit: Vec<GroupCost>,
}

struct SceneStopwatch<'a> {
    renderer: &'a mut Renderer,
    assets: &'a AssetManager,
    size: (u32, u32),
    scene: &'a RenderScene,
    things: &'a [DrawnThing],
    start: Instant,
    time: Duration,
}

impl SceneStopwatch<'_> {
    fn draw(&mut self, scene: &RenderScene) -> Result<DrawingCost> {
        let time = self.renderer.measure(scene, self.assets, self.size)?;
        if time.gpu.passes.is_empty() {
            let message = "this graphics card does not tell how long it works on a picture";
            return Err(Error::new(ErrorCode::Unsupported, message));
        }
        Ok(DrawingCost {
            gpu_ms: time.gpu.frame_ms,
            cpu_ms: time.cpu_ms,
            passes: time.gpu.passes,
        })
    }
}

impl Stopwatch for SceneStopwatch<'_> {
    fn time_without(&mut self, left_out: &[usize]) -> Result<DrawingCost> {
        // What the frames before left behind, such as buffers and shadow maps, changes first.
        const FRAMES_TO_SETTLE: usize = 3;
        const FRAMES: usize = 5;
        let things = self.things;
        let left_out = left_out.iter().map(|&index| &things[index]);
        let scene = scene_without(self.scene, left_out);
        for _ in 0..FRAMES_TO_SETTLE {
            self.draw(&scene)?;
        }
        let frames: Vec<_> = (0..FRAMES)
            .map(|_| self.draw(&scene))
            .collect::<Result<_>>()?;
        let passes = frames[0].passes.iter().map(|first| {
            let times = frames.iter().flat_map(|frame| &frame.passes);
            let times = times.filter(|time| time.pass == first.pass);
            PassTime {
                pass: first.pass,
                ms: median(times.map(|time| time.ms).collect()),
            }
        });
        Ok(DrawingCost {
            gpu_ms: median(frames.iter().map(|frame| frame.gpu_ms).collect()),
            // Other programs only ever make it longer.
            cpu_ms: frames
                .iter()
                .map(|frame| frame.cpu_ms)
                .fold(f64::INFINITY, f64::min),
            passes: passes.collect(),
        })
    }

    fn used_time_ratio(&self) -> f64 {
        self.start.elapsed().as_secs_f64() / self.time.as_secs_f64()
    }
}

impl Runtime {
    /// Of the `most` most expensive things in the picture of this moment. The game stands still meanwhile, for about
    /// this long.
    pub fn measure_drawing_costs(&mut self, most: usize, time: Duration) -> Result<DrawingCosts> {
        self.prepare_capture(false)?;
        let scene = self.extract_now(false, HistoryUse::Read)?;
        self.update_ui(0.0);
        self.finish_picture()?;
        let order = self.order_picture(scene)?.ok_or_else(no_renderer)?;
        let graphics = self.graphics.as_mut().ok_or_else(no_renderer)?;
        let renderer = graphics.thread.renderer_mut();

        let whole = scene_without(&order.scene, std::iter::empty());
        load_all(renderer, &whole, &order.assets, order.size)?;
        let things = list_things(&self.world, &order.scene, renderer.drawn_materials());
        let kinds = things.chunk_by(|left, right| left.kind == right.kind);
        let mut end = 0;
        let kinds = kinds.map(|kind| {
            end += kind.len();
            (end - kind.len()..end).collect()
        });
        let kinds: Vec<Vec<usize>> = kinds.collect();
        let mut stopwatch = SceneStopwatch {
            renderer,
            assets: &order.assets,
            size: order.size,
            scene: &order.scene,
            things: &things,
            start: Instant::now(),
            time,
        };
        // It ends with the whole picture, so nothing is missing from the next frame of the game.
        let found = find_most_expensive(&mut stopwatch, &kinds, most);
        self.pace.last_frame = Instant::now();
        let found = found?;

        let group = |(group, cost): (Vec<usize>, DrawingCost)| GroupCost {
            things: group.iter().map(|&index| things[index].clone()).collect(),
            cost,
        };
        let costs = found.things.into_iter();
        Ok(DrawingCosts {
            whole: found.whole,
            least: found.least,
            kinds: kinds.into_iter().zip(found.kinds).map(group).collect(),
            things: costs
                .map(|(index, cost)| (things[index].clone(), cost))
                .collect(),
            unsplit: found.groups.into_iter().map(group).collect(),
        })
    }
}

/// Up to a few seconds, as something may be missing from the disk.
fn load_all(
    renderer: &mut Renderer,
    scene: &RenderScene,
    assets: &AssetManager,
    size: (u32, u32),
) -> Result<()> {
    const MOST_TIME: Duration = Duration::from_secs(5);
    const LEAST_FRAMES: u32 = 8;
    let start = Instant::now();
    let mut frames = 0;
    while frames < LEAST_FRAMES || (renderer.has_assets_left() && start.elapsed() < MOST_TIME) {
        renderer.measure(scene, assets, size)?;
        frames += 1;
    }
    Ok(())
}
