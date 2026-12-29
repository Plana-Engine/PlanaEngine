//! What the graphics card sorts out the objects for.

use crate::draw_lists::{CasterKind, DrawList, Moment, SurfaceKind};
use crate::frustum::Frustum;
use crate::globals::FrameView;
use crate::local_lights::LocalShadowView;
use crate::passes::culling::CullView;
use crate::shadow_cascades::ShadowCascades;
use crate::toon::ToonPasses;

pub fn shadow_cull_views(
    cascades: &ShadowCascades,
    local_shadows: &[LocalShadowView],
) -> Vec<CullView> {
    let mut views = Vec::new();
    for (cascade, view_projection) in (0..).zip(&cascades.view_projections) {
        let frustum = Frustum::new(view_projection).without_near_side();
        let mut push = |list| {
            views.push(CullView {
                list,
                frustum,
                leaves_out_light_sources: false,
            });
        };
        for casters in CasterKind::ALL {
            push(DrawList::SunShadow { cascade, casters });
            if cascades.draws_far_plants[cascade as usize] {
                push(DrawList::FarPlants { cascade, casters });
            }
        }
    }
    for (index, shadow) in (0..).zip(local_shadows) {
        let frustum = Frustum::new(&shadow.view_projection);
        for casters in [CasterKind::Solid, CasterKind::Shaded] {
            views.push(CullView {
                list: DrawList::LocalShadow { index, casters },
                frustum,
                leaves_out_light_sources: shadow.leaves_out_light_sources,
            });
        }
    }
    views
}

pub fn main_cull_views(
    view: &FrameView,
    has_kind: [bool; SurfaceKind::COUNT],
) -> impl Iterator<Item = CullView> {
    let frustum = Frustum::new(&view.view_projection);
    SurfaceKind::all()
        .filter(move |kind| has_kind[kind.index() as usize])
        .map(move |kind| CullView {
            list: DrawList::Surfaces(kind, Moment::Early),
            frustum,
            leaves_out_light_sources: false,
        })
}

pub fn toon_cull_views(view: &FrameView, passes: ToonPasses) -> impl Iterator<Item = CullView> {
    let frustum = Frustum::new(&view.view_projection);
    let lists = [
        (DrawList::ToonOutline, passes.outline),
        (DrawList::ToonHair, passes.hair_depth),
    ];
    let wanted = lists.into_iter().filter(|(_, is_wanted)| *is_wanted);
    wanted.map(move |(list, _)| CullView {
        list,
        frustum,
        leaves_out_light_sources: false,
    })
}
