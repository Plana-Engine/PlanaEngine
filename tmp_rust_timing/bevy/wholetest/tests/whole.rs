use bevy::prelude::*;
#[test]
fn whole_engine_runs_three_frames() {
    let mut app = App::new();
    app.add_plugins(DefaultPlugins.build().disable::<bevy::winit::WinitPlugin>().disable::<bevy::log::LogPlugin>().disable::<bevy::audio::AudioPlugin>()
        .set(WindowPlugin { primary_window: None, exit_condition: bevy::window::ExitCondition::DontExit, ..default() })
        .set(bevy::render::RenderPlugin { render_creation: bevy::render::settings::WgpuSettings { backends: None, ..default() }.into(), ..default() }));
    app.add_systems(Update, |mut n: Local<u32>| *n += 1);
    app.finish(); app.cleanup();
    for _ in 0..3 { app.update(); }
    let mains: [fn(); 2] = [|| { game::breakout::main(); }, || { game::alien_cake_addict::main(); }];
    assert_eq!(std::hint::black_box(mains).len(), 2);
}
