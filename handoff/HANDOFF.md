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

Rounds 13 to 16 are folded in: puddle shores in A, box clusters, wires in the anti-aliasing history and the depth
prepass changes in B.

Leave the local branches as they are; nothing has to be rewritten (agreed with the coordinator, 2026-12-24).
When a slot comes, start a new branch from the main of that moment and cherry-pick the commits of that bundle onto it, in
this order.

A, up to `ac8d8deff`:

- `3af4dd4c2` Trace the sun's shadows so that their edges widen with distance
- `7325b6047` Record the look-dev golden with the traced sun shadow
- `bef4b1cac` Put mesh particles into the ray traced scene
- `8944dfca4` Adapt the traced sun shadows to the split renderer
- `fbde9ae24` Light scenes from rectangles and from glowing meshes, with emission in nits
- `4173feaa9` Trace the shadows of panels and read the probes in passes of their own
- `977cbdd73` Test the traced panel shadows and mark the panel's color field
- `240e490ae` Trace the reflections of glass from its front pane
- `16e8d0466` Show reflections and prepass light the surface a custom shader makes
- `cc51b6cd4` Keep the direction of ambient light on toon clothes and skin
- `3e8349775` Match rough probe reflections to the light of the place they are seen in
- `bfe27cf7f` Trace the reflections of rough surfaces at one pixel in four
- `e92eb2e35` Trace a ray for thin parts that no neighbour reflects for
- `9db5c7845` Give the embers of the campfire their glow in nits
- `ba1988d6b` List the entry points of custom surface shaders in one place
- `ac8d8deff` Keep the light of a rough road out of the puddle beside it

B, after A, up to `7b8e9926b`.
Never stop at `d0bc86324`: without the commit after it, the scene has no depth at low settings.

- `9b6cbf11b` Let the bumps of a normal map shade each other from a light level with the surface
- `5551a29ba` Light custom opaque surfaces with the same shader variant as the default ones
- `3cef6b007` Start the scene depth from the prepass so that hidden surfaces are not lit
- `01a11d26d` Cut masked surfaces the same way in the depth prepass and the lit pass
- `d5b28f845` Keep more detail of a moving view in the anti-aliasing history
- `dddd2735e` Sharpen the anti-aliased image where it moves
- `d3f21b7f1` Average grazing reflections of curved surfaces over the pixel
- `2d6dce462` Keep more anti-aliasing history on wires and bars
- `8e9e72ac8` Let a model hold its arms away from its body in retargeted motion
- `69b1749db` Keep the sample character's hands out of its shorts
- `ca65a347e` Tint the toon rim light with the surface's hue
- `155ca60ac` Double the default resolution of local light shadows
- `56ab13aa9` Filter local light shadows with a smooth kernel
- `75930b9a7` Match the renderer's own default shadow atlas to the tuning default
- `99a043199` Prototype: keep the history of thin highlights a frame misses
- `6d1252424` Prototype: forget thin highlights when the light on the surface goes down
- `9c03397cc` Prototype: keep only lines, not noise, and forget them when the light changes either way
- `0a8b69d34` Test that a line thinner than a pixel stays in motion and goes out with the light
- `e169bb875` Read material textures a mip finer under temporal anti-aliasing
- `dd6cfa122` Filter sun shadow maps with the smooth kernel of the local lights
- `744ea5b41` Test that the edge of a sun shadow map is a straight line
- `3b8fa28c3` Set the shadow tests to the approved defaults
- `a7dd17751` Shade the side of toon characters away from the light
- `c519d18a8` List a decal only in the clusters its box reaches
- `66a69c4f4` Keep the wires of a mesh in the anti-aliasing history
- `1304b45e7` Refit the ray structures of characters the fast way
- `d0bc86324` Leave the depth of the prepass alone in the lit pass
- `094074f00` Always draw the depth prepass
- `7b8e9926b` Keep the reflection history of thin bars

C, after B, these commits only (its branch still sits on `d0bc86324`, which does not matter for cherry-picking):

- `d67993378` Put furnished rooms behind the alley's windows
- `15ec1a25e` Stain the plaster of the alley where water runs and splashes
- `4855c7987` Light the alley's rooms with probes instead of the open sky
- `19e80f86d` Let the alley's road show its age
- `e63819fd3` Draw the shore of the alley's puddles smoothly up close
- `2cb4fb0c6` Hang lamps where the alley's cross streets were lit from nowhere
- `7e7b78ee4` Narrow the bright rim at the shore of the alley's puddles
- `83ad9ff92` Give the alley's houses real walls toward the cross streets
- `5f6f47be1` Mark the alley's brick walls with soot and rain
- `4e4b03e22` Let the alley's puddles end between the stones of the asphalt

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

Working limit at night 5.7 ms.
With rooms and stains, wide view: night 5.08 to 5.16, day 3.31 to 3.34 (before round 16: 5.73 and 3.61).
Low settings (no reflections, traced shadows, GI or AO), night: 3.50 before, 2.96 now.
Round 16: the lit pass wrote the depth of the prepass again, which cost a third of it (1.65 to 1.13).
The prepass now always runs, so nothing else has to write depth; only reflection probe faces do.
Structures that are refitted are built with FAST_BUILD: ray scene 0.226 to 0.148, trace cost unchanged.
The stains of bundle C cost 0.12 and its window rooms 0.1.
The wider GI volume (12 x 13 x 51 probes) costs about 0.03, the mean of five views, as large as the noise.
Next options: shadow maps without a fragment shader for opaque casters (about 0.07), the parked shadow cache.

Tried in the saving rounds without a gain: skipping lights whose shadow is 0 (5.21 against 5.21); tracing whole 2x2 quads
for rough reflections (0.73 against 0.73, `tools/captured_shaders/`).
The light lists are tight: 4.6 listed per pixel,
3.5 in range, 2.9 facing.
The ray scene update is half character refit (0.11) and
half top level (0.11); the top level is relative to the camera, so it cannot be kept between frames.

## Gaps still open, roughly by how much a player notices

Ranking of round 19, by eye, from 7 cameras by day and night with everything merged:

1. (Done, `4855c7987`: windows were gray panels by day, because the rooms lay outside the GI volume and got the open sky.)
2. (Done, `19e80f86d`: the road was empty and even.)
3. (Left as it is: dark doors in day shade. Their paint reflects 0.042, and probes every 0.25 m instead of 1 m give the
   same brightness; not compared with a path traced picture.)
4. (Done, `2cb4fb0c6`: even night fog, two point lights without a lamp. No GPU cost. The two new lamps cast no shadow.)
5. (Done, `19e80f86d`, `e63819fd3`, `7e7b78ee4`: puddle edges looked cut out, and close up the mask's pixels showed.)

New ranking (round 22, by eye, seven cameras by day and night and the ends of the alley):

1. (Done, `5f6f47be1`: brick without stains. LayeredSurface dirt 0.5 on the brick, 73 more decals, 169 of at most 256.
   Total GPU time unchanged within noise.)
2. (Done, `4e4b03e22`: a hard step from water to soaked asphalt. The height map of the asphalt's scan, downloaded with
   the owner's yes and kept out of git, goes into the baked water level of the decal.
   `LayeredSurface.slang` is unchanged
   and not used on the road: it places its puddles by noise.
   GPU time differs by less than 0.02 ms. Limits: a faint bright
   rim around stones up close by day, texels of 4 mm.)
3. Lamp shadows are equally sharp near and far from what casts them.
   Next: pictures first, then the
   owner's yes.
4. The cross streets end after one house on each side.
5. Surfaces look flat up close (postponed relief).

End walls cost about 0.07 ms at night (shadows and geometry).

Checked in round 20 and right: day glass at the brick windows (a camera at the pane, looking along the mirrored ray with the
Fresnel share as exposure, expects 1 to 4 of 255 and the pane shows 6 to 13), and soaked asphalt (0.55 to 0.65 of dry, found
by darkening the dry view by exposure until it matches).

Lamp shadows are not in the first five; the owner put distance dependent ones off, so pictures and an OK come first.
The older list, by subject:

1. (Done: the bright line at the shore of puddles.)
2. Lamp shadows have the same soft edge near and far from the object, and a faint ripple at 4x zoom.
3. (Done: thin bars and pipes reflect the right light since "Trace a ray for thin parts", in bundle A.)
4. (Mostly done: the mesh of air conditioners has the right brightness; it is still grainier than a 3x render, and its left
   edge is dotted.)
   ReconstructViewNormal is wrong on wires one pixel wide, which darkens their sun rays and AO a little.
5. Noise of rough reflections in motion, measured as the difference of two films with other random sequences
   (`tools/r17noise.py`, rms of 255): road 0.7, plaster 1.0, balcony 2.9 (was 4.4), night window in a wet spot 4.3, mesh of
   the air conditioner 7.8.
   Tried without a gain: shifting the history less for rough surfaces, reading the reflection by surface, no history clamp
   where no neighbour shares the surface.
   The mesh of the air conditioner is put aside after two failed attempts.
   Its noise comes from the reflection rays: none is left with one fixed ray, and without the line memory of TAA it is
   still 6.7.
   Never rejecting the history gives 7.8, and keeping the long history from being blurred or clamped where no neighbour
   shares the surface makes it worse (8.9).
   Not tried: more rays per frame on such pixels, which costs GPU time.
6. Far reflections of rough maps would need a roughness mip bake and a recook.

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
