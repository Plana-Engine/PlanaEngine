# Graphics polishing: handoff of 2026-12-24

Working notes and tools.
This folder never goes into a pull request.
Written on the PC (RTX 5080) before it is turned off.
All work sits in local commits that are not in main; the commit that holds this branch as a parent keeps them alive.

## Branches

#1095 is in main. The three bundles are ported onto main (ed4af1aee), each on top of the one before, one commit per change.
Each becomes its own pull request; none may be opened, and none of these branches pushed, before the coordinator says so.

| Branch | What it holds |
|---|---|
| `claude/next-bundle-a` | Lighting: traced sun shadows with their golden, area lights and emission in nits, panel shadows, glass and rough reflections, custom surface prepass, probe relight, campfire glow in nits |
| `claude/next-bundle-b` | Image quality and speed: white specks, prepass depth, wires, arms, hair rim, lamp and sun shadow filters, mip bias, far side of toon characters |
| `claude/next-bundle-c` | Alley content only: rooms behind windows, stains on the plaster (`scripts/content/city_alley_stains.py`) |

Newer rounds sit on top of `claude/next-bundle-c`, newest tip `claude/next-decal-clusters`:

- `claude/next-puddle-rim`: no bright line at the shore of puddles (belongs with the reflections of bundle A).
- `claude/next-decal-clusters`: a decal is listed only in the clusters its box reaches (belongs in bundle B).

Golden images, measured on Lavapipe against those in main:

| After | What fails its limit |
|---|---|
| A | nothing; `lookdev_day_medium_taa` is already recorded in A, as approved |
| A + B + C | `lookdev_day_medium`, `lookdev_day_medium_fxaa`, `lookdev_day_medium_taa`, `lookdev_night_face`, `cli_point_shadow`: exactly the approved five |

C changes scripts only, so all of these come from B. `horror_lobby_flashlight` and `agent_scene` move a little, within their limits.

`claude/next-rough-ray-noise` is the main line before the port, for lookup only.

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
The five are recorded once, on bundle B's final commit, after a main that holds the pull request about eyes and brows
behind hair is merged (it re-records lookdev_night_face and moves the lookdev_day_medium images around the eyes).
Before recording, compare with main's goldens: only the approved changes outside the eyes, that pull request's look at the
eyes.
Expect a conflict in ToonShading.slang; keep both sides.
If it is not in main yet, tell the coordinator first.
Bundle A alone may move only lookdev_day_medium_taa.
Else: if any other golden moves,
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

Night limit 5.7 ms. Night wide view on the newest tip: 5.69 to 5.74.
The stains of bundle C cost 0.12 (0.07 of it in the depth prepass) and its window rooms 0.1; box clusters win back 0.05.
Reading the noise of LayeredSurface.slang for one axis only won nothing.
Largest night passes: main surface pass 1.6 (0.95 of it local lights, 0.33 of that shadow filtering), reflection trace
0.74, depth prepass 0.36, lamp shadow atlas 0.27, ray scene update 0.22.

Tried in the saving rounds without a gain: skipping lights whose shadow is 0 (5.21 against 5.21); tracing whole 2x2 quads
for rough reflections (0.73 against 0.73, `tools/captured_shaders/`).
The light lists are tight: 4.6 listed per pixel,
3.5 in range, 2.9 facing.
The ray scene update is half character refit (0.11) and
half top level (0.11); the top level is relative to the camera, so it cannot be kept between frames.

## Gaps still open, roughly by how much a player notices

1. (Done: the bright line at the shore of puddles.)
2. Lamp shadows have the same soft edge near and far from the object, and a faint ripple at 4x zoom.
3. (Done: thin bars and pipes reflect the right light since "Trace a ray for thin parts", in bundle A.)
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
   `render_capture` over MCP is a camera cut and only 8 frames: noise and broken edges look far worse than in the game, and
   it cannot show flicker.
   Judge everything that builds up over frames with `mvcap.sh`.
   A plain run ignores
   `content/config/render.json`: to film with reflections, build once with the default quality set to High.
5. `allq_gap.py day|night` lists the GPU time of each pass.
   Only on a real GPU that is idle.
6. `gold.sh <sha>` ran the full suite in WSL; its paths are of this PC.

The comparison page's source is `page/index.html`; its pictures are only on the page itself.
`stash-toon-gi-wip.patch` is an old unfinished change to toon clothes lighting, replaced by 72ba8808e.
