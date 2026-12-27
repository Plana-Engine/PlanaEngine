use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::math::{Quat, Vec3, Vec4, WorldPosition};
use plana_core::reflect::Reflect;
use plana_world::debug_draw::{DebugDraw, LineStyle};

use crate::EditorCommands;
use crate::command::EditorCommand;

pub fn commands() -> Vec<EditorCommand> {
    vec![EditorCommand::control(
        "debug_draw",
        "Draw debug shapes in WorldPosition64 coordinates: give the shapes to draw (Line, Box, Sphere, Axes), each with \
         its own fields. Returns what is drawn now",
        debug_draw,
    )]
}

const COLOR: Vec4 = Vec4::new(0.25, 0.95, 0.40, 1.0);

#[derive(Clone, Debug, Reflect)]
struct Line {
    #[field(required)]
    start: WorldPosition,
    #[field(required)]
    end: WorldPosition,
    #[field(default = COLOR)]
    color: Vec4,
}

#[derive(Clone, Debug, Reflect)]
struct UprightBox {
    center: WorldPosition,
    #[field(default = Vec3::splat(0.5))]
    half_extents: Vec3,
    #[field(default = COLOR)]
    color: Vec4,
}

#[derive(Clone, Debug, Reflect)]
struct Sphere {
    center: WorldPosition,
    #[field(default = 0.5)]
    radius: f32,
    #[field(default = COLOR)]
    color: Vec4,
}

#[derive(Clone, Debug, Reflect)]
struct Axes {
    origin: WorldPosition,
    #[field(default = 1.5)]
    length: f32,
}

#[derive(Clone, Debug, Reflect)]
struct Shapes {
    /// true removes the shapes drawn before
    clear: bool,
    /// Draw a line between two world positions
    line: Option<Line>,
    /// Draw an upright box
    r#box: Option<UprightBox>,
    /// Draw a sphere
    sphere: Option<Sphere>,
    /// Draw the world axes at a point
    axes: Option<Axes>,
    /// false shows the shapes through what stands in front
    #[field(default = true)]
    depth_test: bool,
    /// How many frames the shapes stay; without it they stay until clear
    #[field(at_least = 1.0)]
    duration_frames: Option<u32>,
}

fn debug_draw(commands: &mut EditorCommands, params: Shapes) -> Result<Json> {
    let world = &mut commands.runtime_mut().world;
    let Some(drawn) = world.service_mut::<DebugDraw>() else {
        return Err(Error::new(
            ErrorCode::Unsupported,
            "this engine draws no debug shapes",
        ));
    };
    let style = |color| LineStyle {
        color,
        depth_test: params.depth_test,
        frames: params.duration_frames,
    };
    if params.clear {
        drawn.clear();
    }
    if let Some(line) = &params.line {
        drawn.line(line.start, line.end, style(line.color));
    }
    if let Some(shape) = &params.r#box {
        let color = style(shape.color);
        drawn.wire_box(shape.center, shape.half_extents, Quat::IDENTITY, color);
    }
    if let Some(sphere) = &params.sphere {
        drawn.wire_sphere(sphere.center, sphere.radius, style(sphere.color));
    }
    if let Some(axes) = &params.axes {
        drawn.world_axes(axes.origin, axes.length, style(COLOR));
    }
    Ok(drawn.inspect())
}
