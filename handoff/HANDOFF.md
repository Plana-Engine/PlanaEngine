# Graphics polishing: handoff of 2026-12-24

Working notes and tools.
This folder never goes into a pull request.
Written on the PC (RTX 5080) before it is turned off.
All work sits in local commits that are not in main; the commit that holds this branch as a parent keeps them alive.

## Branches

Main line, one commit per change, in order.
Everything is on `claude/next-rough-rays` (15cd593ed).
It starts on an early
copy of #1095 (merge base of the copy: e1a6f7328), so take the changes over with cherry-pick after #1095 is in main:
`git cherry-pick 9343cbe78^..15cd593ed` holds them all; the bundles below pick from it.

| Bundle | Commits, in order |
|---|---|
| A lighting | 9343cbe78 traced sun shadows, 2835dd08a its golden (approved), a0ab4923a mesh particles in the ray scene, 50ec6091c "Adapt" (squash into 9343cbe78), 997f0fb4c area lights and emission in nits, 021ff9f42 panel shadows and probe pass, 7ecb6265c its test, 02614d8cf glass, 581d85253 custom surface prepass and F0, 72ba8808e toon clothes ambient, c0afcf77d probe relight, 549d402dc rough reflections |
| B image quality and speed | 4d1442ee8 bump shadowing (white specks), 873882de5 same shader variant for custom surfaces, 3d4a0cb5f depth from the prepass, b9a3c1502 masked surfaces, cd636ce20 and 99756811f walking sharpness, d578d6400 and d4ca5a712 wires, eb624aa3b and 487a9f022 arm spread, de8364b96 hair rim, b176717fe + 7d087d4eb + 9661ad72f lamp shadows, d4d917667 + 2e5e94b1c + 3bfbe5e14 (squash) + 67b288c01 line memory, 2a161f51d mip bias (drop 85fdb48dd and its revert ba5d4c831), 3c876d16e + 4532b1261 sun shadow kernel, 49c0171a2 approved test values, 15cd593ed far side of toon characters with its test (after 72ba8808e of A) |
| C alley content | 8ad319ef0 window rooms, and the wall dirt that is only in `dirt/` (not yet moved into `scripts/content/fetch_city_alley.py`) |

The sun shadow kernel (3c876d16e) builds on the lamp kernel (7d087d4eb), and rough reflections on the probe relight.
Put a commit's own test and docs with it.
Expect conflicts where #1095 split the renderer files.

15cd593ed "Shade the side of toon characters away from the light": the owner picked option 2 (strong shade) on a card,
2026-12-24 04:26 UTC.
It is `ToonShadingParams::FarSideShadowRatio` 0.35, as in the commit.
Cost about 0.01 ms.
Full suite with option 2: the same 4 of 1533 fail as before.
Of the images only lookdev_day_medium, its fxaa and taa
versions and lookdev_night_face move, all in the approved five; the pick covers these new pictures.
Known limit: with the sun at the side the shade on chest and face can look like patches.
It is left to the toon thread.
Tried and dropped: no key light at all on the far side (black at night where nothing else lights it), the shade color of
the file as MToon uses it (white in this sample, so no change), half strength before the light cap (the cap undoes it).
`tools/sunset.py` makes the scenes with the sun in front, beside and behind; `tools/roundcap4.py` captures them.

Other tips:

| Branch | What it is |
|---|---|
| `next-round11`, `next-handoff` | older tip of the main line; the main line with this folder on top |
| `next-shadow-cache-kept` | Parked: cached layer for still casters in local lights. |
| `parked-relief-prototype` | Parked: relief (parallax) on bricks. A prototype, put off for its cost. |
| `parked-alpha-coverage` | Parked: minified alpha masks as coverage. No visible gain. |
| `next-normal-variance-port`, `normal-variance` | Parked: wider cooked roughness from normal map mips. Needs a recook; not approved. |
| `next-area-graph`, `next-glass-layer`, `tmp-everything`, `tmp-panel-color` | Earlier states of A before the port to the split renderer. For lookup only. |
| `city-alley` | The first alley scene. Most of it is in main. |

## Before the pull requests

`merge_todo.md` lists what to do when #1095 is in main (campfire emission in nits, #1105, goldens).
`pr/` has the Korean
texts with @BLANKS@ for the numbers of the final commit.
No pull request until the coordinator says so.

Approved by the owner, 2026-12-24 02:53 UTC: hair rim, arms 8 degrees out, lamp shadow atlas 4096 with the smooth filter,
sun shadow filter scale 1.0; new goldens lookdev_day_medium, lookdev_day_medium_fxaa, lookdev_day_medium_taa,
lookdev_night_face, cli_point_shadow; three test values (done in 49c0171a2).
Approved 04:26 UTC: the strong far side shade in four of these goldens (not
cli_point_shadow).
The five are recorded once, on bundle B's final commit after main is merged; if any other golden moves,
stop and prepare before/after pictures.
Tolerances stay.
Nothing else is approved:
not `horror_lobby_flashlight`, not reflections on by default.
The wire fix, walking sharpness and alley dirt were shown to
the owner and move no golden.

Full suite on 549d402dc (Lavapipe): 1533 tests, 4 fail, all of them comparisons with the five approved goldens.
Still without a test: the wire fix, the hair rim colour, the smooth filter of lamp shadows.
A custom shader's load time was not measured.

## GPU time (RTX 5080, 1920x1080, reflections High, alley wide view)

Night limit 5.7 ms. Now: day 3.48, night 5.52 to 5.58.
Close view: day 2.87, night 4.55 to 4.69.
Largest night passes: main surface pass 1.6 (0.95 of it local lights, 0.33 of that shadow filtering), reflection trace
0.74, depth prepass 0.36, lamp shadow atlas 0.27, ray scene update 0.22.

Tried in the saving rounds without a gain: skipping lights whose shadow is 0 (5.21 against 5.21); tracing whole 2x2 quads
for rough reflections (0.73 against 0.73, `tools/captured_shaders/`).
The light lists are tight: 4.6 listed per pixel,
3.5 in range, 2.9 facing.
The ray scene update is half character refit (0.11) and
half top level (0.11); the top level is relative to the camera, so it cannot be kept between frames.

## Gaps still open, roughly by how much a player notices

1. Rough reflections (High only) leave faint dots on plaster and broken thin edges, against every pixel traced.
   In work on `next-rough-ray-noise`.
   
2. Lamp shadows have the same soft edge near and far from the object, and a faint ripple at 4x zoom.
3. A thin bright line at the shore of puddles; it is there with every pixel traced, so look at the material.
4. The mesh of air conditioners sparkles in motion.
5. Far reflections of rough maps would need a roughness mip bake and a recook.

The polishing rounds cover the scene only (agreed 2026-12-24 04:27 UTC): lighting, shadows, reflections, materials, image
quality, GPU time.
Of toon characters only the approved commits go into the bundles.
Gaps for the later toon thread:

- With the sun at the side, the far side shade on chest and face can look like patches (15cd593ed).
- The sample character has no face SDF texture, so its face shade follows the mesh normals.

## Rebuilding the alley captures

Scripts expect the worktree root as the current folder, and many hold the path `C:\PlanaEngine.worktrees\rays`; change `R`.

1. `python scripts/content/fetch_city_alley.py` downloads the alley's assets into gitignored folders and cooks them.
   `tools/kitcook.py` rebuilds only the kit.
   Downloaded and cooked files are not in this branch.
2. `python handoff/tools/gap.py` writes `content/local/scenes/tmp_gap/`, then `python handoff/tools/make_view_scenes.py`
   adds the close-ups.
   `sequences/` holds the camera paths.
3. `EXE=plana.exe python -B scratch/roundcap3.py <tag> [views]` makes the still views into `scratch/rounds/<tag>/`.
   Copy the tools to `scratch/` first; they import each other from there.
4. `mvcap.sh <name> <exe> [scene]` keeps 24 frames of a walk as the game draws them, `flickm.py` scores flicker.
   `render_capture` over MCP draws a settled frame, so it cannot show flicker.
   A plain run ignores
   `content/config/render.json`: to film with reflections, build once with the default quality set to High.
5. `allq_gap.py day|night` lists the GPU time of each pass.
   Only on a real GPU that is idle.
6. `gold.sh <sha>` ran the full suite in WSL; its paths are of this PC.

The comparison page's source is `page/index.html`; its pictures are only on the page itself.
`stash-toon-gi-wip.patch` is an old unfinished change to toon clothes lighting, replaced by 72ba8808e.
