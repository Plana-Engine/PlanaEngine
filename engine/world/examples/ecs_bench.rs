use plana_world::entity::EntityId;
use plana_world::pool::Open;
use plana_world::query::{Query, With};
use plana_world::world::World;
use plana_world::{Component, Reflect};
use std::hint::black_box;
use std::time::Instant;
macro_rules! comps { ($($n:ident { $($f:ident)* })*) => { $(#[derive(Component, Reflect, Clone, Debug, PartialEq)] pub struct $n { $(pub $f: f32),* })* } }
comps!(A { a b c d e f g h i j k l m n o p } B { a b c d } C { a b c d } D { a b c d } E { a b c d } Tenth { a b c d } Hundredth { a b c d });
struct Rng(u64);
impl Rng { fn next(&mut self, n: usize) -> usize { self.0 = self.0.wrapping_mul(6364136223846793005).wrapping_add(1442695040888963407); (self.0 >> 33) as usize % n } }
fn best(rounds: usize, mut f: impl FnMut()) -> f64 { let mut b = f64::MAX; for _ in 0..rounds { let s = Instant::now(); f(); b = b.min(s.elapsed().as_secs_f64()); } b * 1e6 }
fn mean(rounds: usize, mut f: impl FnMut()) -> f64 { let mut t: Vec<f64> = (0..rounds).map(|_| { let s = Instant::now(); f(); s.elapsed().as_secs_f64() * 1e6 }).collect(); t.sort_by(f64::total_cmp); t[rounds / 2] }
fn fill(w: &mut World, i: usize) -> EntityId {
    let e = w.spawn("");
    w.insert(e, A::default()); w.insert(e, B::default()); w.insert(e, C::default()); w.insert(e, D::default()); w.insert(e, E::default());
    if i % 10 == 0 { w.insert(e, Tenth::default()); } if i % 100 == 0 { w.insert(e, Hundredth::default()); }
    e
}
fn rss() -> f64 { std::fs::read_to_string("/proc/self/statm").unwrap().split(' ').nth(1).unwrap().parse::<f64>().unwrap() * 4096.0 / 1048576.0 }
fn main() {
    let n: usize = std::env::args().nth(1).unwrap().parse().unwrap();
    let r = 10 + 2_000_000 / n;
    let before = rss();
    let mut w = World::new(1);
    let t = Instant::now();
    let mut ents: Vec<_> = (0..n).map(|i| fill(&mut w, i)).collect();
    let show = |name: &str, x: f64| println!("{n:>7} {name:<34} {x:>10.2}");
    show("spawn all (us)", t.elapsed().as_secs_f64() * 1e6);
    show("memory (MiB)", rss() - before);
    show("walk &mut A &B", best(r, || for (a, b) in &mut w.split::<Query<(&mut A, &B)>>() { a.a += b.a; }));
    show("walk 5", best(r, || for (a, b, c, d, e) in &mut w.split::<Query<(&mut A, &B, &C, &D, &E)>>() { a.a += b.a * c.a + d.a * e.a; }));
    show("walk id &mut A Option<&Tenth>", best(r, || for (id, a, b) in &mut w.split::<Query<(EntityId, &mut A, Option<&Tenth>)>>() { a.a += b.map_or(id.index as f32, |b| b.a); }));
    show("walk 2, 1 in 10", best(r, || for (a, b) in &mut w.split::<Query<(&mut A, &Tenth)>>() { a.a += b.a; }));
    show("walk 2, 1 in 100", best(r, || for (a, b) in &mut w.split::<Query<(&mut A, &Hundredth)>>() { a.a += b.a; }));
    show("walk A With<Tenth>", best(r, || for a in &mut w.split::<Query<&mut A, With<Tenth>>>() { a.a += 1.0; }));
    let mut g = Rng(5);
    let pick: Vec<_> = (0..1000).map(|_| ents[g.next(n)]).collect();
    show("1000 random gets", best(200, || { let q = w.query::<&B>(); let mut t = 0.0; for &e in &pick { if let Some(b) = q.get(e) { t += b.a; } } black_box(t); }));
    show("20 components off and on", mean(200, || { for _ in 0..20 { let e = ents[g.next(n)]; w.remove::<B>(e); w.insert(e, B::default()); } }));
    show("20 entities out and in", mean(200, || { let k: Vec<_> = (0..20).map(|_| g.next(n)).collect(); for &i in &k { w.despawn(ents[i]); } for &i in &k { if !w.entities().is_alive(ents[i]) { ents[i] = fill(&mut w, i); } } }));
    show("20 changes, then walk 2", mean(100, || { for _ in 0..20 { let e = ents[g.next(n)]; w.remove::<B>(e); w.insert(e, B::default()); } for (a, b) in &mut w.split::<Query<(&mut A, &B)>>() { a.a += b.a; } }));
    let mut s = None;
    show("snapshot", best(20, || s = Some(w.capture_snapshot().unwrap())));
    show("restore", best(20, || w.restore_snapshot(s.as_ref().unwrap()).unwrap()));
    let _: Option<Open> = None;
}
