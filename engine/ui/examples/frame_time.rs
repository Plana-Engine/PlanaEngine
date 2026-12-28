//! How long a frame of the UI takes: `cargo run --release -p plana_ui --example frame_time`.

use std::rc::Rc;
use std::time::Instant;

use plana_core::error::Result;
use plana_core::files::MemoryFiles;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, Reflect};
use plana_ui::resources::UiViewport;
use plana_ui::{UiFrame, UiWorld, UiWorldConfig};
use plana_world::Resource;
use plana_world::components::ChildOf;
use plana_world::entity::EntityId;
use plana_world::world::World;

const STYLES: &str = r#"{
  "palette": {"gray": [0.5, 0.5, 0.5, 1], "dark": [0.2, 0.2, 0.2, 1]},
  "text_styles": {"item": {"color": "gray", "size_pixels": 18}},
  "panel_styles": {"gray": {"background_color": "gray"}, "dark": {"background_color": "dark"}}
}"#;
const FONT: &[u8] = include_bytes!("../../content/fonts/pretendard/Pretendard-SemiBold.otf");
const SCREEN: &str = r#"{"Node": {"width": "100%", "height": "100%", "flex_wrap": "Wrap"}}"#;
const COLUMN: &str =
    r#"{"Node": {"width": "180px", "flex_direction": "Column", "padding.top": "4px"}}"#;

#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Hud {
    row_style: String,
}

struct Scene {
    ui: UiWorld,
    game: World,
}

impl Scene {
    fn new() -> Result<Self> {
        let files = MemoryFiles::default();
        files.set("engine://fonts/pretendard/Pretendard-SemiBold.otf", FONT);
        files.set("engine://ui/default_styles.json", STYLES);
        let strings = r#"{"item": "아이템 {index} x {count}"}"#;
        files.set("engine://localization/engine_ko.json", strings);
        let mut config = UiWorldConfig::new(Rc::new(files));
        config.default_language = "ko".to_owned();
        let mut ui = UiWorld::new(config)?;
        ui.load_styles()?;
        ui.set_language("ko")?;
        let mut game = World::new(0);
        game.register_game_resource::<Hud>();
        Ok(Self { ui, game })
    }

    fn add(&mut self, parent: Option<EntityId>, components: &str) -> Result<EntityId> {
        let world = self.ui.world_mut();
        let entity = world.spawn("");
        let components = Json::parse(components.as_bytes())?;
        world.patch_components_json(entity, &components, FieldFilter::All)?;
        if let Some(parent) = parent {
            let parent = world.entities().make_ref(parent);
            world.insert(
                entity,
                ChildOf {
                    parent: Some(parent),
                },
            );
        }
        Ok(entity)
    }

    fn update(&mut self) -> Result<()> {
        let frame = UiFrame {
            delta_sec: 1.0 / 60.0,
            display: UiViewport {
                width_pixels: 1920,
                height_pixels: 1080,
            },
            ..UiFrame::default()
        };
        self.ui.update(Some(&self.game), &frame)
    }

    /// Prints the shortest of the frames, each after a `change`.
    fn measure(
        &mut self,
        name: &str,
        frames: u32,
        change: impl Fn(&mut Self, u32) -> Result<()>,
    ) -> Result<()> {
        let mut shortest_ms = f64::MAX;
        for frame in 0..frames {
            change(self, frame)?;
            let start = Instant::now();
            self.update()?;
            shortest_ms = shortest_ms.min(start.elapsed().as_secs_f64() * 1000.0);
        }
        let drawn = self.ui.draw_list().commands.len();
        println!("{name}: {shortest_ms:.2} ms, {drawn} draw commands");
        Ok(())
    }
}

/// 50 columns of 19 rows, and the columns.
fn build_rows(row: &str) -> Result<(Scene, Vec<EntityId>)> {
    let mut scene = Scene::new()?;
    let root = scene.add(None, SCREEN)?;
    let mut columns = Vec::new();
    for _ in 0..50 {
        let column = scene.add(Some(root), COLUMN)?;
        columns.push(column);
        for _ in 0..19 {
            scene.add(Some(column), row)?;
        }
    }
    Ok((scene, columns))
}

fn measure_nodes() -> Result<()> {
    let row = r#"{"Node": {"height": "10px", "margin.bottom": "2px"}, "Panel": {"style": "gray"}}"#;
    let (mut scene, columns) = build_rows(row)?;
    scene.measure("1000 nodes, first frame", 1, |_, _| Ok(()))?;
    scene.measure("1000 nodes, unchanged", 10, |_, _| Ok(()))?;
    scene.measure("1000 nodes, every column wider", 10, |scene, frame| {
        for column in &columns {
            let node = format!(r#"{{"Node": {{"width": "{}px"}}}}"#, 181 + frame);
            let node = Json::parse(node.as_bytes())?;
            let world = scene.ui.world_mut();
            world.patch_components_json(*column, &node, FieldFilter::All)?;
        }
        Ok(())
    })
}

fn measure_bindings() -> Result<()> {
    let row = r#"{"Node": {"height": "10px", "margin.bottom": "2px"}, "Panel": {"style": "gray"},
        "UiBind": {"bindings": [{"to": "Panel.style", "from": "Hud.row_style"}]}}"#;
    let (mut scene, _) = build_rows(row)?;
    scene.update()?;
    scene.measure("950 bindings, all changed", 10, |scene, frame| {
        let row_style = if frame % 2 == 0 { "dark" } else { "gray" }.to_owned();
        scene.game.set_resource(Hud { row_style });
        Ok(())
    })
}

fn measure_texts() -> Result<()> {
    let mut scene = Scene::new()?;
    let root = scene.add(None, SCREEN)?;
    for index in 0..500 {
        let count = index % 7;
        let text = format!(
            r#"{{"Node": {{}}, "Text": {{"key": "item", "style": "item", "args": {{"index": {index}, "count": {count}}}}}}}"#
        );
        scene.add(Some(root), &text)?;
    }
    scene.measure("500 texts, first frame", 1, |_, _| Ok(()))?;
    scene.measure("500 texts, unchanged", 10, |_, _| Ok(()))
}

fn measure_scrolling() -> Result<()> {
    let mut scene = Scene::new()?;
    let list = scene.add(
        None,
        r#"{"Node": {"width": "600px", "height": "800px", "flex_direction": "Column", "overflow_y": "Scroll"}}"#,
    )?;
    for _ in 0..999 {
        let row =
            r#"{"Node": {"height": "40px", "flex_shrink_factor": 0}, "Panel": {"style": "gray"}}"#;
        scene.add(Some(list), row)?;
    }
    scene.update()?;
    scene.measure("list of 999 rows, scrolling", 10, |scene, frame| {
        let scroll = format!(
            r#"{{"ScrollPosition": {{"offset_pixels": [0, {}]}}}}"#,
            4000 + frame * 13
        );
        let scroll = Json::parse(scroll.as_bytes())?;
        scene
            .ui
            .world_mut()
            .patch_components_json(list, &scroll, FieldFilter::All)
    })
}

fn main() -> Result<()> {
    measure_nodes()?;
    measure_bindings()?;
    measure_texts()?;
    measure_scrolling()
}
