# Graphics polishing: handoff of 2026-12-24

Working notes and tools.
This folder never goes into a pull request.
Written on the PC (RTX 5080) before it is turned off.
All work sits in local commits that are not in main; the commit that holds this branch as a parent keeps them alive.

## State of 2026-12-26 17:30 KST (newest)

- `claude/cascade-casters` (on main 7ffe3543, NOT built): 4be3f80b5 reads the finest sun cascade that holds a point (one function,
  `SunCascadeShare` in PbrCommon.slang, for every reader) and leaves casters wholly inside the finer cascade out of the next one.
  25b7d174d draws no cascades when the sun is 0. Keep the first only if it saves 0.1 ms in one of alley and crowd; it moves the
  borders between cascades, so it needs before/after pictures and the owner's yes. After #1235 the sun test should use
  `GetSunIntensityBelowClouds()`.
- Counted, not timed: caster change 55 to 64 % of the cascade triangles remain. Dropped: cascade levels by texel size, finer light lists.
- Exposure passes with a fixed exposure: at most 0.02 ms (histogram), left alone.
- Async compute, estimate from the old night table (5.3 ms): 0.74 ms of compute could move (RayScene 0.22, probe GI 0.23, fog 0.29); AO is a
  fullscreen graphics pass. The best partner is the shadow passes (0.70 ms); guess of the gain 0.2 to 0.3 ms.
- Depth-first: Slang writes no `Invariant` decoration, `precise` included. Both passes use `VertexMain`, as the color pass on main does.
  Texts: pr_clouds_ko.md (@CHECKS@), pr_depth_ko.md (@RESULT@, @COST@, @CHECKS@).
- To do on the PC, on the coordinator's word: rebuild lightbase and rerun [sky] and [gi], cover 0.75 to 1 by eye, depth-first pictures
  and timing, build and time cascade-casters. Order of the pull requests: clouds after #1235, then depth-first if it pays.
- The clouds' newest local work is on `tmp-sky-weather2`, never pushed, kept in the bundle of the backup folder.

## State of 2026-12-26 15:45 KST

- In main: #1218 (computed sky, e6287be5) and #1234 (levels of flat-colored meshes, 7ffe3543). Local branches gone.
- Crowd of 2,000 mannequins, RTX 5080, Release, 1080p: 10.86 -> 4.25 ms GPU. Clouds add 0.02 to 0.03 ms (noon 0.706 / 0.725 / 0.731,
  sunset 0.830 / 0.852 / 0.856 at cover 0 / 0.4 / 0.7), measured before the weather pull request was merged in.
- `claude/sky-clouds` (main merged in): the owner said "put it in as it is" on 12-26 13:51 KST, so no change of look. It opens after
  the weather pull request #1235 is in main. The link to the weather is on the local trial branch `tmp-sky-weather2`, never pushed:
  857936427, 6a69ff7c6 and 8afcb83a8 (closed clouds drift with the wind, travel wraps around 0, test that draws clouds). NOT built.
  To do: build, look at cover 0.75 to 1 (no doubled clouds, no dip in brightness, 0.85 as in the approved picture), full suites on
  Windows and Linux, open with pr_clouds_ko.md. Page: https://claude.ai/artifact/D3gY3XK3xp3Dhdf2Ej16gz
- `claude/depth-first`: main of 14:38 merged in, build paused at 766 of 861. scratch/timing/prep.sh does the rest (build, alley models,
  build without the change), then scratch/timing/timing.py depth. Same picture required. It lacks #1234, so merge main first.
  Then cascade levels by texel size.
- One job at a time times or builds on the PC; the coordinator gives the turns.

## State of 2026-12-25 22:00 KST

- #1164 holds main 7b83b3d8 (head e79bc449a), auto-merge on.
- `claude/graphics-quality` is the one combined pull request on that head: 63 commits, goldens recorded, all tests and
  clang-tidy passed. Text: `pr/pr_one_ko.md`, complete.
- 23:36: #1164 is in main (b2a26c48), its branch is gone. The combined PR is #1176, head 511af1537, auto-merge on.
  `tmp-trial5` is it merged with #1167 and #1168 (no conflict). Follow-ups on performance: `claude/next-sun-shadow`,
  local, no change yet; toon characters and probe captures still read the sun cascades (PbrLit.slang:490, :850).
- 22:40: the dither fix is folded in, the seven goldens belong to it, all 1880 Windows tests pass too. #1167 and #1168
  are in the merge queue around #1164; `tmp-trial5` tries them together.
- When #1164 is in main: `git rebase --onto origin/main e79bc449a`, check that the tree is
  the same as before, push, open the pull request, assignee, auto-merge.
- After it is in main: recook `content/local` (schema 3) with `scripts/content/fetch_city_alley.py`. The models alone are
  not enough: textures and sky are refused too, and the road is then drawn without its texture.

## Branches

The three bundles sit on main ea636f79c (with #1119, the eyes and brows), each on top of the one before, one commit per change.
Each becomes its own pull request; none may be opened, and none of these branches pushed, before the coordinator says so.
The older `claude/next-bundle-a`, `-b` and `-c` hold the same commits on ed4af1aee and are kept unchanged.

| Branch | What it holds |
|---|---|
| `claude/next-main2-a` | Lighting: traced sun shadows with their golden, area lights and emission in nits, panel shadows, glass and rough reflections, custom surface prepass, probe relight, campfire glow in nits |
| `claude/next-main2-b` | Image quality and speed: white specks, prepass depth, wires, arms, hair rim, lamp and sun shadow filters, mip bias, far side of toon characters |
| `claude/next-main2-c` | Alley content only: rooms behind windows, stains on the plaster (`scripts/content/city_alley_stains.py`) |
| `claude/next-main2-d` | Bundle D, on C: `20e404591` relief depth of a material (engine, off by default), `a8401a0de` relief on the alley's brick. The coordinator decided it (2026-12-24 15:14 UTC), not the owner: the PR says so. |
| `claude/next-main2-e` | Bundle E, on D: `8ed99b376` the cross streets go on between houses and end at a house (alley content only) |
| `claude/next-main2-f` | Bundle F, on E: `c4f7d6806` contrast and dithering, `4e2de8268` GPU time of every pass. Goes into pull request B. **Approved by the owner on 2026-12-25 with seven goldens, see round 29.** |
| `claude/next-main2-g` | Bundle G, on F: `78129d211` solid shadow casters without a fragment shader. Pull request B. Needs nothing from F, so it can go in without it. |
| `claude/next-main2-h` | Bundle H, on G: `b2147da65` rough reflections without the outermost tenth of the lobe. Pull request B. Needs nothing from F or G. |
| `claude/next-main2-i` | Bundle I, on H: `1adceb1fd` multi-bounce ambient occlusion with `tests/render/TestAmbientOcclusion.cpp`. Pull request B. Needs nothing from F, G or H; alone on E it passes every golden as it is. |
| `claude/next-main2-j` | Bundle J, on I: `e64c79996` metal is lit where reflection and probe rays hit it. Pull request B. Needs nothing from F to I. |
| `claude/next-main2-k` | On J: `1242637ed` detail levels of meshes. Pull request B. Approved by the owner on 2026-12-25, see round 34. |
| `claude/next-main2-l` | Bundle L, on J, beside K: `c3a16ed64` no sky light in closed rooms. Pull request B. |
| `claude/next-main2-m` | Bundle M, on L: `08b07d686` fog slices over the distance. Pull request B. |
| `claude/next-main2-n` | Bundle N, on M: `459df0ff2` smooth reflections take the light around the reflected direction. Pull request B. Needs nothing from F to M except the shader file as L left it. |
| `claude/next-main2-o` | Bundle O, on N: `1b0d1dc04` ray hits scatter what a dielectric reflects. Pull request B. Builds on J. |
| `claude/next-ao-history-kept` | Dropped in round 37: keeps the ambient occlusion of the last frames. In no bundle; its test was never built. |
| `claude/next-fog-depth-kept` | Dropped: skips fog froxels behind walls, 0.04 ms for 100 lines. In no bundle. |

Four pull requests, not five (coordinator, 2026-12-24 17:05 UTC), on new branches made when the bundles are ported:

1. A, lighting (`handoff/pr/pr_bundle_a_ko.md`).
2. B, image quality and speed (`handoff/pr/pr_bundle_b_ko.md`).
3. Only `20e404591` of D, the engine's relief depth with its tests (`handoff/pr/pr_bundle_d_ko.md`).
4. The alley, scripts only: all of C, `a8401a0de` of D, and E (`handoff/pr/pr_alley_ko.md`, which joins the texts).

The toon thread (branch `claude/project-thread-4yyyhl`) takes these free numbers, so these bundles must not:
`ToonFabricParams.z` and `.w`, `ToonEyeParams.w`, `ToonSpecularParams.w` and a new `ToonFaceShapeParams` (x, y).
Checked up to bundle L: none of them is used.
It merged A and B locally without conflicts.
Its fix for single fringe strands that turn dark
under the far-side shade stays in its branch and goes in after these bundles.

Rounds 13 to 16 are folded in: puddle shores in A, box clusters, wires in the anti-aliasing history and the depth
prepass changes in B.

When a slot comes and main has moved, start a new branch from the main of that moment and cherry-pick the commits of that
bundle onto it, in this order.
Then render the five golden images and compare before recording any of them again.
The size of `GpuSceneGlobals` in `RendererGpuTypes.h` conflicts whenever main adds a field; 1332 bytes after A.

A, on main:

- `e9766e3c8` Trace the sun's shadows so that their edges widen with distance
- `b6679ce8d` Record the look-dev golden with the traced sun shadow
- `3d4e8ecc3` Put mesh particles into the ray traced scene
- `afc9a4088` Adapt the traced sun shadows to the split renderer
- `095c653af` Light scenes from rectangles and from glowing meshes, with emission in nits
- `dbc09d3ad` Trace the shadows of panels and read the probes in passes of their own
- `361a87834` Test the traced panel shadows and mark the panel's color field
- `ad66071cf` Trace the reflections of glass from its front pane
- `b996c5898` Show reflections and prepass light the surface a custom shader makes
- `2787138a6` Keep the direction of ambient light on toon clothes and skin
- `7e3515eed` Match rough probe reflections to the light of the place they are seen in
- `ddc89bf86` Trace the reflections of rough surfaces at one pixel in four
- `4ef1e1895` Trace a ray for thin parts that no neighbour reflects for
- `f3a2a6584` Give the embers of the campfire their glow in nits
- `f2b538305` List the entry points of custom surface shaders in one place
- `781b90aaf` Keep the light of a rough road out of the puddle beside it

B, after A. Never stop at `Leave the depth of the prepass alone in the lit pass`: without the commit after it, the scene
has no depth at low settings.

- `2a31ed5b9` Let the bumps of a normal map shade each other from a light level with the surface
- `277e078f8` Light custom opaque surfaces with the same shader variant as the default ones
- `4bd4c378d` Start the scene depth from the prepass so that hidden surfaces are not lit
- `ea3c17825` Cut masked surfaces the same way in the depth prepass and the lit pass
- `f0378e72b` Keep more detail of a moving view in the anti-aliasing history
- `1a47684c0` Sharpen the anti-aliased image where it moves
- `267fa239d` Average grazing reflections of curved surfaces over the pixel
- `3650bd6bf` Keep more anti-aliasing history on wires and bars
- `5b2a62c20` Let a model hold its arms away from its body in retargeted motion
- `00685f224` Keep the sample character's hands out of its shorts
- `c051c1d89` Tint the toon rim light with the surface's hue
- `75ae980c9` Double the default resolution of local light shadows
- `e42d1c33d` Filter local light shadows with a smooth kernel
- `a9b914321` Match the renderer's own default shadow atlas to the tuning default
- `34e568acf` Prototype: keep the history of thin highlights a frame misses
- `38c63a2c7` Prototype: forget thin highlights when the light on the surface goes down
- `8cf0d4802` Prototype: keep only lines, not noise, and forget them when the light changes either way
- `cb4ec8912` Test that a line thinner than a pixel stays in motion and goes out with the light
- `244f72050` Read material textures a mip finer under temporal anti-aliasing
- `c5ca66ef4` Filter sun shadow maps with the smooth kernel of the local lights
- `a2e2e8519` Test that the edge of a sun shadow map is a straight line
- `17c0af31b` Set the shadow tests to the approved defaults
- `229e22752` Shade the side of toon characters away from the light
- `f10f3178f` List a decal only in the clusters its box reaches
- `403548378` Keep the wires of a mesh in the anti-aliasing history
- `705177d49` Refit the ray structures of characters the fast way
- `3257797f3` Leave the depth of the prepass alone in the lit pass
- `0133f3c6b` Always draw the depth prepass
- `c9cb994d5` Keep the reflection history of thin bars
- `f2aff7d7d` Record the five golden images the approved look changes

C, after B:

- `b2a3fd899` Put furnished rooms behind the alley's windows
- `8c480f7f6` Stain the plaster of the alley where water runs and splashes
- `6a2fdc06e` Light the alley's rooms with probes instead of the open sky
- `06ca4ddd2` Let the alley's road show its age
- `1d7e1d218` Draw the shore of the alley's puddles smoothly up close
- `e84ab006e` Hang lamps where the alley's cross streets were lit from nowhere
- `db2b9bca1` Narrow the bright rim at the shore of the alley's puddles
- `39d3acd36` Give the alley's houses real walls toward the cross streets
- `390fca893` Mark the alley's brick walls with soot and rain
- `6350b996b` Let the alley's puddles end between the stones of the asphalt

Golden images, measured on Lavapipe against those in main:

| After | What fails its limit |
|---|---|
| A | nothing; `lookdev_day_medium_taa` is already recorded in A, as approved |
| A + B before its last commit | `lookdev_day_medium`, `lookdev_day_medium_fxaa`, `lookdev_day_medium_taa`, `lookdev_night_face`, `cli_point_shadow`: exactly the approved five |

The last commit of B records them (2026-12-24): identical to the approved pictures but for the eyes and brows, which are
those of main.
Lavapipe: A 1647 of 1647 pass; A + B 1654, only the 4 golden comparisons fail before recording, and all 6
golden tests pass after it.
C changes scripts only.
 `horror_lobby_flashlight` and `agent_scene` move a little, within their limits.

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
| `next-lamp-penumbra-kept` | Parked: lamp shadows that widen with distance (PCSS, from the size of the source mesh). 0.06 to 0.18 ms at night for under 0.5% of the pixels; advised against and left out. |
| `next-shadow-cache-kept` | Parked: cached layer for still casters in local lights. |
| `next-relief-kept` | The prototype of bundle D. Can go once D is merged. |
| `parked-relief-prototype` | The first try of the same. |
| `parked-alpha-coverage` | Parked: minified alpha masks as coverage. No visible gain. |
| `next-normal-variance-port`, `normal-variance` | Parked: wider cooked roughness from normal map mips. Needs a recook; not approved. |
| `next-area-graph`, `next-glass-layer`, `tmp-everything`, `tmp-panel-color` | Earlier states of A before the port to the split renderer. For lookup only. |
| `city-alley` | The first alley scene. Most of it is in main. |

## Port to main at the pull request slot

From the coordinator, 2026-12-24 15:07 UTC.
Port once, when #1131 (water ripples), #1123 (GPU upload) and #1137 are all in
main; the coordinator says when.

- #1137 against B: text conflicts only in `engine/render/src/Renderer.cpp` and `tools/cooker/src/GltfCookJob.h`.
- It changes `content/prefabs/lookdev_night/lights.prefab.json` (deep navy sky, approved by the owner).
  Of the five goldens
  only `lookdev_night_face` should change: record that one again and check the other four by rendering them.
- Scene colour is limited to the 16-bit float range (`LimitToSceneColorRange`): use it where glass, panels and rough
  reflections write HDR.
- `DistributionGgx` no longer clamps its denominator, so very smooth surfaces get brighter highlights: check puddles, glass
  and chrome for sparkle and reflection noise.
- The skybox has no brightness floor of 0.1 any more: compare the alley's night sky and, if it is darker, set the scene's own
  sky brightness (deep navy).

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
The five are recorded on the last commit of `claude/next-main2-b`, after #1119 (eyes and brows).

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
Fog, round 36: 29 of 64 slices lay within the first meter.
Spread over the distance, 48 are as accurate (`tools/fogref.py`,
`fogcmp.py`): fog 0.44 to 0.33 at night, whole frame about 5.4, 33 MB less.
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
   Tried in round 25, see `next-lamp-penumbra-kept`: advised against.
4. DONE (round 28, bundle E): the cross streets ended after one house on each side.
5. Surfaces look flat up close.
   (Done in round 27, bundle D. Up to 0.07 ms. Edges that looked smeared from the side were the steep walls of missing
   bricks: neither more steps, nor flat-surface derivatives, nor smoother heights helped, filling the holes did.
   Lavapipe on the final `a8401a0de`: 1656 of 1656.
   Its second commit was amended afterwards: only the brick's dirt, 0.35 to 0.25.)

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

## Round 28: cross streets

Houses along the streets at the alley's ends, to 21 m from its middle, two more lamps and two coarse GI volumes.
GPU, engine of bundle D, reflections high: alley views +0.10 to +0.17 ms (worst night view about 5.5), views along a
street +0.6 to +0.8 ms (night 3.9).
In the alley the picture stays, but the house at the far end is a little darker by day: the new houses hide open sky.

Parked in `claude/next-surface-groups-kept` (`228847125`): custom shader surfaces culled and drawn by the GPU in groups.
Draw calls 709 to 381, but the GPU time differs by at most 0.04 ms, so it stays out.
Its new test also still fails,
because no instance counts as culled in the test scene.

A trap: compare only with a scene built by the scripts of the commit before.
The copies of the alley's scenes in
`content/local` were older than bundle D, which made the streets look 0.2 ms dearer than they are.

Lavapipe on the final `8ed99b376`: 1656 of 1656, no golden file touched.
`lookdev_day_medium_taa` differs by at most
1/255 in 20 pixels between two runs of the same engine code, so that much is noise between runs.

## Round 29: indoors and outdoors together

The horror sample's hotel next to the alley.
At 16 times the exposure the hotel shows no light leaks, and GI works.

1. DONE: contrast in `ColorGrading` was a straight line around middle gray and cut the dark to black.
   It is a power now.
   Pixels at exactly 0: bar 76 to 2 %, corridor 12 to 0 %.
2. DONE: bands in dark gradients. 16 bits until the last pass, which dithers to 8 bits (`Dither.slang`).
   `MotionSharpenPass` became `DisplayOutputPass` and always runs, so a check in `TestLookDevScenes.cpp` that it runs only
   with sharpening is gone: name it under "느슨해진 검사".
3. Left out: multi-bounce occlusion (Jimenez 2016) for creases.
   At most 6 of 255 steps of difference indoors.

Lavapipe on `4e2de8268`: 1652 of 1658.
The 6 failures are goldens only.
`horror_lobby_flashlight` gets visibly lighter in the dark (SSIM 0.587).
`lookdev_day_medium`, `_fxaa`, `_taa`, `lookdev_night_face`, `cli_point_shadow` and `agent_scene` move by about one step of
255 through the dithering (SSIM 0.9979 to 0.9987, limit 0.999).
APPROVED by the owner on 2026-12-25 02:51 UTC (card "고치고 7장 찍기"): F goes into pull request B, and exactly these seven
goldens may be recorded again.
Record them ONCE, at the port onto main after #1131 and #1137, not before.
The tolerances stay as they are.
The card said that the lobby shows a little more in the dark and that the other six look the same.
If one looks different from that, or an eighth golden fails, stop and ask.
Round 39 moves `horror_lobby_flashlight` by a further 0.0009 RMSE.
Round 34 (K) goes in too, so its changes to the three day goldens are recorded in the same single run.

Night GPU times before this round are slightly too low: only 63 of 69 passes were timed (wide 5.57 measured, 5.60 real).
Now, night wide, mid, back, low: 5.60, 5.54, 5.33, 5.61 ms. Day: 3.65, 3.59, 3.65, 3.61 ms. Tool: `frametime.py`.

## Round 30: cheaper shadow maps

Solid casters are drawn first with depth only, cut away materials and characters after them with the fragment shader.
Alley wide: night 5.62 to 5.49 ms, day 3.67 to 3.59 ms. Sun maps 0.44 to 0.36, lamp atlas 0.286 to 0.265.
Lavapipe on `78129d211`: the same 6 golden failures as F, and all 11 pictures equal F's to the last bit.

Left out: sun maps of 1024 while the sun is traced.
It saves 0.16 ms, but glass highlights and toon characters read the
maps, and both get coarser.
Casters smaller than 2 or 4 texels: no time saved.

## Round 31: dots in rough reflections

`SampledLobeShare` 0.9 in `ScreenReflections.slang`.
Noise of the night walk (`r17noise.py`, rms of 255), before and after:
road 1.66 and 1.44, puddle 1.94 and 1.53, wet spot 2.69 and 2.05.
Brightness at most 1 % lower.
Day walk: noise equal or a little lower, the road 3 % brighter.
No GPU time.
0.7 gets 1.11, 1.26 and 1.76, but shortens the reflections visibly, so it stays out.
`r31films.sh` films the variants all at once: 5 minutes for six films instead of 6 each.
Films need an engine built with `ScreenReflectionQuality::High` as the default in `RenderSettings.h`; never commit that.

Lavapipe on `b2147da65`: the same 6 golden failures as F, nothing new.
`lookdev_day_medium_taa` came out different in that run (965 pixels by 1, one by 4 of 255), but five more runs of the same
engine equal the picture before the change to the last bit.
So the test itself varies now and then under load; not
looked into yet.

## Round 32: black corners between bright walls

Found in `lookdev_materials.scene.json`, the first look outside the alley and the hotel.
Round 29 had left this fit out
because the hotel moves by 6 of 255 at most: its walls are dark.
Between bright walls it is up to 24.
Test: light left beside a block, bright floor 0.46 before and 0.85 after, dark floor 0.45 and 0.51.
No GPU time.
Alley: mean brightness within 0.5 %.
`--capture <PNG>` with `--frames 120` shoots a scene in 2 s; `glass.py` now needs `path` instead of `output_path`.
Lavapipe on `1adceb1fd`: the same 6 golden failures as F and no new one, 1653 of 1659 pass.
Golden images move by at most 5 of 255 against G.

## Round 33: black metal in mirrors

`ShadeHit` dropped the colour of metal.
It now scatters 0.45 of it (`RoughSpecularShare`).
All of it (1.0) was tried first: three probe GI tests fail, because a closed room of white metal then never gets dark.
Those tests are unchanged; "Probe GI reads how metallic a surface is from its texture" got one more check, metal against black.
Alley: mean brightness within 0.4 %, no GPU time.
Seen in the same scene and left: the blue and green balls have visible corners in their outline (their mesh is coarse).
Lavapipe on `e64c79996`: the same 6 golden failures as F and no new one.
Against I only `horror_lobby_flashlight` moves, by
1 of 255.
Not yet run alone on E.

## Round 34: mesh detail by its error in pixels

`1242637ed` on `claude/next-main2-k`.
APPROVED by the owner on 2026-12-25 02:54 UTC (card "넣고 3장 다시 찍기"): it goes into pull request B.
Approved with it: recording `lookdev_day_medium`, `_fxaa` and `_taa` (part of the seven of round 29, recorded once at the
port) and `TestMeshLod.cpp` rewritten from 13, 26 and 48 m to the one-pixel rule.
Tolerances unchanged, no other golden or test condition.
The commit sits beside `-j`, so L and the later ones do not hold it: at the port pick it after J.
Do not extend it before the racing stage: the owner put further work on detail levels off until then.
Its texts are in pull request B already.
After the merge the models must be cooked once again.
Levels switched at 13, 26 and 48 m whatever the size of the mesh.
Now: the coarsest level that strays less than a pixel (`MeshLod.h`).
The cooker counts turned normals and shifted texture coordinates in the error; without them the wooden crate changed its
shading.
It keeps every vertex that a morph moves: the first version turned the face's expression off a few meters away.
Night 5.51 to 5.21 ms, day 3.60 to 3.41 ms.
Difference to the finest level (rmse of 255): night 1.63 to 1.03, day 2.30 to 1.76.
Needs all models cooked again: `recook.sh`, then `keepmat.py` (the walls' materials are cooked after the models).
Before that, copy `content/cooked` to `scratch/cooked_old`.
`expr.sh` compares an expression at 3, 6 and 10 m.
`TestMeshLod.cpp` is rewritten, and `lookdev_day_medium`, `_fxaa` and `_taa` move by 0.0040 to
0.0081 (limit 0.004).
Lavapipe on `41a77d11d`: 1657 of 1663 pass, the same 6 golden failures as F.
At 10 m the bright ring in the hair breaks a little differently.
`AssetSchemaVersion` went from 1 to 2, so a model cooked before the change is never drawn with the new rule: the loader
refuses it with "schema 1, this build reads 2; cook it again", and the build cooks committed models again by itself.
Models in `content/local` need `recook.sh`.
Lavapipe on `1242637ed`: the same 6 golden failures, and the static audit fails in WSL only because of the leftover
folder `games/showcase` in `/root/plana-checks/src`.
Nobody has confirmed whose it is: leave it, and count that failure
as a problem of the machine, not as a pass.
What is left: no blend between levels, no impostors, the hair ring at 10 m.
`lod_walk_day.mp4` and `golden34.png` on the page were for the owner's decision.
Changes from frame to frame peak at the
same frames and sizes before and after, so no new pop was measured.

## Round 35: sky light in closed rooms

`c3a16ed64` on `claude/next-main2-l`, on top of `-j`; it goes into pull request B. It does not hold K.
Shaders and two tests only.
Found with a test room (`room.py`, `roomshot.sh`).
Bright lines along the edges of a dark room: a ray's hit read the probes 0.8 of the bias back along the ray, past the
start of a short ray, through the wall and out of the volume.
Now `SeenDistance` limits the way back.
A dark room started bright: points whose probes held nothing yet took the sky.
Inside a volume they are dark now.
Mean of the dark room (0 to 255) after 30, 120 and 900 frames: 200, 112, 100 before; 78, 93, 98 after.
The alley looks the same once settled (rmse 0.17 at 1200 frames); at 240 frames by day it was 1% too bright, now 1% too
dark.
No measurable GPU time.
Left: small bright dots and diagonal bands on the wall of the dark room with reflections High, where few rays find the
bright doorway.
The volume should reach a little into the walls: a rare ray that starts at an edge ends inside overlapping walls.
Cause found: the two random numbers of a ray are both `InterleavedGradientNoise`, so rays of neighbours line up in
diagonals.
A hash per pixel removes the bands and cuts the flicker of the room by 18%, but the alley gets noisier: road by
day 1.26 to 1.45, wet spot by night 2.00 to 2.17 (`nzcmp.py`, `r36films.sh`).
Dropped; blue noise was not tried.
Lavapipe on `c3a16ed64`: 1654 of 1661 pass; the 6 golden failures of F and the static audit (leftover folder).
Four runs before it died: once WSL ran out of memory beside another build, three times it went down for an unknown reason.
`gold8.sh` with `JOBS=8` and nothing else running went through; `wslwatch.sh` keeps a log.

## Round 36: fog slices over the distance

`08b07d686` on `claude/next-main2-m`, on top of `-l`; it goes into pull request B.
48 slices instead of 64, spread evenly over the first metre and then by the logarithm of the distance.
Fog by night 0.44 to 0.33 ms; the difference to 256 slices went from 0.88 to 0.84 (thick haze 1.66 to 1.59).
40 slices were worse.
Lavapipe on `08b07d686`: 1655 of 1662 pass; the same 6 golden failures of F and the static audit (leftover folder).

## Round 37: blotches in the ambient occlusion, dropped

Nothing goes into a bundle.
Stair-shaped blotches on smooth walls near a corner (`lookdev_materials`, box 0,400,400,725) come from the ambient
occlusion: 2 slices of 4 steps, with random numbers that repeat every 4 by 4 pixels.
24 slices of 24 steps are smooth.
Measured against those on the same frames of the walk by day (rmse of 255, all of the frame / the character / flicker
of the frame), old 3.43 / 3.54 / 1.67:

- History of the last frames on the same surface, 16 frames: 3.69 / 4.39 / 1.77; 8 frames: 3.59 / 4.04 / 1.73.
  A still view gets smooth.
  Parked on `claude/next-ao-history-kept`.
- Random numbers that do not repeat, tiles of 4 by 4 shifted by noise: 3.47 / 3.47 / 1.77; a hash per pixel:
  3.46 / 3.48 / 1.74.
  The blotches turn into a fine grid or into grain, as visible as before.

A capture counts as a camera cut and averages 8 frames, however long the engine ran before it, so judge noise in films.
Films of the still view (`still37.py`) agree: difference 2.33 old, 2.31 tiles, 2.32 hash.
Flicker there falls from 0.91 to 0.51 and 0.54, but the grid and the grain stay visible, and the walk does not gain.
Tools: `ao37.py` (still views of the occlusion), `r37films.py` and `r37cmp.py` (the walk, by region).
They need the shader of the parked branch (`so_new.slang`).
What is left to try: more samples (cost), or a wider filter that follows the surface.

## Round 38: smooth surfaces reflected the open sky

The three most visible differences by day, seen from walking height, reflections Off (the default):

1. Window trims in the shade shone white.
   Fixed in bundle N.
2. Glass by day is flat black where it faces into the alley.
3. The far orange house is saturated and even, without any haze by day.

Cause of 1: without traced reflections a surface shows the prefiltered sky.
The relighting (`7e3515eed`) faded out with
roughness, and compared the light that falls on the surface, not the light around the reflected direction.
Now `GiLookup.slang` reads both directions from the same eight probes, and its alpha holds the reflected luminance.
Read in the lit pass instead, the same picture cost 0.2 to 0.29 ms; in the lookup pass it costs 0.04 to 0.06.
RMSE to the picture with reflections High (0 to 255), reflections Off: day walk 15.5 to 12.8, brick wall 11.8 to 4.8,
south end 5.8 to 4.2, night north end 2.5 to 2.5.
Night walk got worse, 5.2 to 5.7: the puddle is darker, because a
mirror shows one lamp or window that the average does not know.
Tried: relighting the sky fully and probes only when rough.
The night stays (5.3), the day gains half as much (14.9).
Tools: `r38cmp.sh`, `r38num.py`, `cost38.py` (needs the shaders copied to `scratch/v38m` and `v38n`), `film38.sh`.

White dots on trims in captures with reflections High do not show in films: a capture is a camera cut and averages 8
frames only.
Judge dots in films.
The old `tmp_gap/q_*` scenes are stale copies of the alley without the street GI volumes: make views with `cams38.py`.
GPU idea not taken: drawing the shadow cascades in turns saves about 0.27 ms, but moving shadows lag on glass and fog.

## Round 39: colours in reflections and bounced light

Started from gap 2 of round 38, glass that is black by day.
It is right as it is: a pane reflects 4 to 8% of a wall in
the shade, and the room behind it gets little light.
Raising the room albedo from 0.12 to 1 changed a pane by under 1 of 255.

Found on the way: with the glass turned into a mirror (`ShadesGlass` shows `ScreenReflection.rgb`), the wall in it had 0.18
to 0.46 of the blue and 0.30 to 0.66 of the red of the wall itself.
Ray hits dropped the specular of dielectrics.
`ShadeHit` now adds 0.45 of the reflection colour for every surface and takes it from the diffuse part: 0.36 to 0.70 and
0.35 to 0.78.
The rest is dirt and blur of the panes.
Without the second half a white room returns 101.8% of its light; "Probe GI follows light that changes for good"
caught it (126 frames, limit 120; 114 before the round, 106 now).
Alley 1% brighter, GPU time unchanged.
`r39cmp.sh` compares scenes, the visualization modes skip the tone curve, so never
compare them with a lit picture.

## Notes of 2026-12-25 03:55Z
- A crowd CPU PR comes after our bundles: it edits MeshCooker.cpp, RendererObjects.cpp, RendererScene.cpp, RendererLocalLights.cpp, MotionHistory, RenderExtract.cpp.
- main already uses asset schema version 2, so K (round 34) must take 3 at the port of B; the crowd PR the one after.
- A later PR makes asset paths keep the file extension and brings a script that rewrites unmerged branches: run it on what is still local.
- A is ported on `claude/graphics-lighting` (0de1f93a3); pushed once, right after #1151 is in main; `scratch/res1151.py` moves A's two lines.

## Round 40: blotches of sky light on matte surfaces
`claude/next-main2-p` (e9a0466b4, on O). `IntegrateIrradiance` in `IblBake.slang` adds up every texel of an 8x8 mip of the
sky, weighted by solid angle and cosine, instead of 64 random directions. New test in `TestSkyTexture.cpp`.
It moves the three goldens lookdev_day_medium, _fxaa and _taa over the limit (RMSE 0.0088): the owner is asked on the page
(`#gold40`). Do not record them before a yes. main changed `AddReflectionProbeFilterPasses`: look at it at the port.
Seen, not fixed: blocky vertical streaks of ambient occlusion in the shade between the two balls of lookdev_day.

## Port of A to main (2026-12-25)
- Branch `claude/graphics-lighting`: 16 commits of A, one commit with nits for the showcase models, merges of main.
- Order: #1151, A, #1141, then B, D, the alley. After #1151: merge origin/main, `tools/res1151.py` (two lines move), build, tests,
  push once, open the pull request with `pr/pr_bundle_a_ko.md`, auto-merge on.
- Suite 1775 of 1775 on 0de1f93a3. Showcase: `tools/pages.py <root> <out>` captures its pages (RMSE to main at most 1.1).
- GPU, each branch's own alley: day main 3.4, A 3.5 ms; night main 5.3, A 6.3 ms (`tools/pl_root.py`). Over the 6.0 ms limit until B.
- Throwaway branch `claude/next-b-speed`: ten speed commits of B on A (277e078f8 4bd4c378d ea3c17825 f10f3178f 705177d49 3257797f3
  0133f3c6b 78129d211 b2147da65 08b07d686), the first part of B. Night 6.27 to 4.46 ms, day 3.53 to 2.85.
- main reads asset schema 2: `recook.sh`, then the textures of `content/local/textures/city_alley`, the two wall materials and the sky.
  Do not run `keepmat.py` after a schema change: it puts back files of the old schema.

## State of 2026-12-25 15:45 KST
- Pull request A is https://github.com/Plana-Engine/PlanaEngine/pull/1164 (`claude/graphics-lighting`, head 3fdee4632), auto-merge on.
- Owner approved round 40 (card 05:18Z "넣기"): e9a0466b4 goes into B; its three goldens are among the seven recorded once at the port.
- B starts from `claude/next-b-speed` (ten speed commits on A before #1151), after #1141 is in main. No fifth pull request.
- Night of A outside the GPU error window: 5.90 ms, day 3.50. To do: two or three clean repeats, one value in the text of #1164.
- 13:52-14:03 KST: an old exe with newer shaders and --no-validation gave NVIDIA driver errors. `pl_root.py` now checks with validation first.
- `/root/plana-checks` in WSL is shared with `wsl_checks.sh` of every worktree: touch it only under its lock. Its old `bin/content` (12-13)
  makes the two content_check tests fail on a main with #1140; remove it under the lock once the coordinator agrees.
- Next round: dark square blocks in the shadow between the two balls of lookdev_day (guess: ambient occlusion or contact shadow).

## Port of B (prepared 2026-12-25 15:55 KST, dry run in git objects on #1164)
Order changed by the coordinator: #1141, then A (#1164, auto-merge off until then), then B.
Pick in this order on a new branch from the main that holds A:
```
277e078f8 4bd4c378d ea3c17825 f10f3178f 705177d49 3257797f3 0133f3c6b 78129d211 b2147da65 08b07d686
2a31ed5b9 f0378e72b 1a47684c0 267fa239d 3650bd6bf 5b2a62c20 00685f224 c051c1d89 75ae980c9 e42d1c33d a9b914321 34e568acf 38c63a2c7 8cf0d4802 cb4ec8912 244f72050 c5ca66ef4 a2e2e8519 17c0af31b 229e22752 403548378 c9cb994d5 c4f7d6806 4e2de8268 1adceb1fd e64c79996 1242637ed c3a16ed64 459df0ff2 1b0d1dc04 e9a0466b4
```
- Conflicts: `TestCustomSurfaceShader.cpp` at ea3c17825 (put the "A hole a custom surface shader cuts" test before "Waves of a body")
  and `RenderLookTuning.cpp` at 229e22752 (keep `.Advanced()` of main, then the FarSideShadowRatio field with its range).
- Left out: alley commits and 20e404591, a8401a0de, 8ed99b376 (D and the alley), f2aff7d7d (old goldens).
- 34e568acf, 38c63a2c7, 8cf0d4802 are prototypes of one feature: squash them with cb4ec8912 into one commit.
- 1242637ed: AssetSchemaVersion becomes 3 (main has 2); cook the models again.
- Against c8cef626 (#1141) B adds two files to A's conflicts: `OcclusionCulling.slang` (one line) and `TestProbeGi.cpp`.
- Record once, on the last commit: horror_lobby_flashlight, lookdev_day_medium, _fxaa, _taa, lookdev_night_face, cli_point_shadow,
  agent_scene. Any other golden that moves: stop and ask. Tolerances stay.
- Blanks in `pr/pr_bundle_b_ko.md`: @MS@, @MS_B@, @COUNT@, @TESTS@, @GOLDENS@, @CHECKS@.

## No probe capture bug in A (16:55 KST, corrects an earlier note)
Captures draw with `PbrDoubleSidedPipeline`, whose `FragmentMain` has `ReadsScreenLight` false: it reads neither the traced panel shadows nor
the GI lookup, even when the globals name them. A capture test gave the same light with rays and with shadow maps on the unfixed code, so it
was dropped. The new order in the merge with #1141 (captures before `FillScreenTextureGlobals`) stays as structure; it fixes nothing visible.
Real, older than A, and gone with #1141: a new probe at the place of a removed one is never captured (the slot keeps the old key).
Open: the face globals keep `CameraOrthographic` of the main view, so captures under an orthographic camera use its view direction.
GPU of A alone in its own alley, 3 runs: night 5.93 to 6.03, day 3.53 ms (`scratch/stagea`; the alley in `rays` needs B and gives 7.8).

## CI findings of A (fixed locally, not pushed)
- ff6afcbb6: clang-tidy unchecked optional in TestScreenReflections.cpp ("Thin rough bars"). It does not know Catch's REQUIRE: use
  `test::ValueOf(...)`, also for tests of B and D. The other tests of A are fine by reading.

## Trial merge with #1141 (head 64c3dc6f), 17:20 KST
`res1141.py` resolves all seven files, incl. the two test fixes the build asked for (`MaterialPath::InGame`, `CustomSurfaceEntryPoints.size()`).
Local commit a5eca8fed on `tmp-trial` (worktree lightbase, detached; NEVER push, it holds another PR). Windows debug builds.
After "#1141 is in main": merge origin/main into `claude/graphics-lighting`, run the script, compare with `git diff tmp-trial`, push once.

## Dark blocks between the balls of lookdev_day (round 41, approved)
Cause, measured: the ambient occlusion takes 2 directions x 4 steps per pixel, and the noise repeats every 4x4 pixels, so all of a block
misses or meets a ball together. The rough dark pedestal shows mostly probe specular, which `ComputeSpecularOcclusion` cuts by that value.
With 32 directions it is smooth. Shadow, GI and TAA are not the cause; with reflections High it does not show.
Same cost, no gain (rmse to 32 directions in the shade 12.4 now): golden-ratio frames, stratified directions, XeGTAO's Hilbert R2 noise
(9.3, but cloudy patches). 4 directions: a quarter of the error of the picture (0.65 to 0.21). Next: measure its GPU time. It moves goldens.
Measured: 0.09 ms at 1080p, day and night. Only lookdev_day_medium, _fxaa and _taa go over their limits.
Approved by the owner on 2026-12-25 10:16 UTC (card "넣기"): `b_ao4.patch` goes into B; the three day goldens carry it in the same single
recording; tolerances unchanged. Goes in after e9a0466b4. PR B's text has it as item 20, the orthographic fix as item 21.

## For B
Patches to apply last, in this order: `b_ortho.patch`, `b_ao4.patch` (git am).
Small commit with a test: `CameraOrthographic = 0` in `UploadReflectionProbeFaceGlobals` (captures under an orthographic camera).
Test: capture under a perspective camera, switch to an orthographic one, picture; recapture, picture; both the same.

## Trial port of B (2026-12-25 19:30 KST, local branch `tmp-trial-b`, worktree lightbase, NEVER push: it holds #1141)
All of B on the trial merge of A, #1141 and main 5f333b82d. Four conflicts, resolutions kept by git rerere:
- `OcclusionCulling.slang` at ea3c17825: keep `InstanceFlagsDrawnOneByOne`. `TestCustomSurfaceShader.cpp`: both tests.
- `RendererScene.cpp` at 0133f3c6b: only the unconditional `PrepassDepthBindless` line; the exposure buffer is set in FillCameraGlobals.
- `RenderLookTuning.cpp` at 229e22752: both parts. `TestProbeGi.cpp` at 459df0ff2: keep `<utility>`.
- No conflict, but wrong: 1242637ed must set `AssetSchemaVersion = 3u` (it says 2, as main does now).
- Last two commits: `b_ortho.patch`, `b_ao4.patch`.
#1141 left the merge queue at 10:14 UTC: its new sim_step rule refuses the test #1162 added. Its thread has to change the test.

## One graphics PR after #1164 (coordinator, 2026-12-25 11:16 UTC; the owner wants everything finished fast)
B, D's engine commit and the alley go up as ONE pull request. Text: `pr/pr_one_ko.md` (replaces the three texts). Content is frozen.
Throwaway stack: local branch `tmp-one` in lightbase on `tmp-base4` = #1164 + #1141 at 59808991 + main 342e65f3. Never push it.
Real branch later: new `claude/graphics-quality` from main once #1141 and #1164 are in, then `git cherry-pick tmp-base4..tmp-one`.
Order there: B (44 commits), clang-tidy fixes, 20e404591, the ten commits of C, a8401a0de, 8ed99b376.
Occlusion: four directions stay. Half resolution is as good on a still picture and cheaper, but worse while walking, with and without the
contact shadows (whole picture 3.88 to 3.57, character 4.80 to 3.45). Depth mips can save 0.05 ms at most. Tools: `aowalk.py`, `aotime.py`.

## After #1176: sun shadow maps and TAA rules (2026-12-26 02:20 KST; nothing committed yet)
#1176 = `claude/graphics-quality` 511af1537, in the merge queue. #1168 is in main.
TAA pass at night 0.182 ms: no wire rule 0.185, no thin highlight 0.166, no thin surface 0.173, no line memory 0.112, none 0.098.
What each buys in motion is not compared; delete nothing before that.
Sun prototype (`sunproto.py`, temporary shader edit): one cascade, glass traces its own sun ray in PbrLit. Day -0.25 ms, night -0.22 ms.
One cascade without the ray: 0.90% of pixels change by day, nearly all window glass (`casc.py`). With the ray 0.25%.
Toon rays: no clear extra gain, and the ray hits the character's own body, so toon characters have to keep reading the maps.
A real version needs a second transparent shader for ray query devices, also for custom surfaces and cooked shaders, and four maps elsewhere.
Main checkout: 2651 cooked files of schema 1; main reads 2 since #1148, #1176 makes it 3. Cook only after pull and build (release, debug).

## Follow-ups after #1176, results (2026-12-26 03:20 KST; nothing committed, nothing to push)
Sun shadow: dropped. With one map the building's shadow on a close toon character is gone (day, Shot_Medium). Two maps plus a glass ray: 0.10-0.15 ms.
TAA rules: all stay. Films of the day walk: without the wire or highlight rule the mesh of the air conditioners breaks up, without memory it is dots;
without the thin surface rule the fire escape flickers. Together 0.085 ms. `rulewalk.py` films, `fm2.py` flicker.
Probe light at half resolution: `GiLookupPass` 0.133 to 0.039 night, 0.138 to 0.040 day, before the upsample. Dropped, not built.
Still lamps' shadows: `LocalShadowAtlasPass` is 0.161 in all. Dropped, not built again (`next-shadow-cache-kept`: about 860 lines).
Reflection rules: none costs more than 0.01 ms; shared rays save 0.32 night, 0.26 day. Films with reflections on are still missing.
Films take reflections High only from an engine built with it as the default; `content/config/render.json` did not switch them on.
`render_capture` is a camera cut: dots on the road seen there at night do not show in films without reflections. Check with reflections on.
State: lightbase has `RenderSettings.h` changed to High and `plana.exe` built from it; `plana_keep.exe` beside it is the right engine.

## Round 42: bright dots flashing on the night road (2026-12-26 04:20 KST)
Branch `claude/next-reflection-dots` (local, on top of `claude/graphics-quality`), one commit, not pushed as a branch of its own.
Cause: rays pass through glass and hit the lamp housing behind it; `SampleVisibleHit` then took the last frame's colour, which is the bright pane.
Fix: `|| IsGlassAt(Uv)` in `ScreenReflectionRays.slang`. No GPU time, brightness 1.0003, test "A wall behind a glowing pane...".
Not the cause: missing history, the linked light sources (`nolamp`), the light of ray hits (`capothers`), pixels marked as light source.
Dropped: weighting by brightness (dims the lamp in the puddle, day road -2.6 %), a limit on the ray's brightness (rough floors lose real light of small bright lamps).
Films with reflections on: `film.py <day|night> <name>`, sets them with `--rpc tuning_patch`, no engine change needed. 100 s, two at once are fine once the first has read its shaders.
The default in `RenderSettings.h` is back to Off and lightbase's `plana.exe` is rebuilt from it.
Next: test the four history pixels one by one instead of `FindSurfaceInHistory` (Olejnik, SIGGRAPH 2026).

## Round 43: lamp glow in fog flickered (2026-12-26 05:00 KST)
Branch `claude/next-graphics` (local, on main f5e0144ae): the round 42 fix 6ad67a68f and 9ce56ce75 "Sample every fog cell at its own depth". Not pushed, no PR.
The branch `claude/next-reflection-dots` holds the same round 42 fix on the old base.
Gap ranking of the merged main: 1. flicker of the glow under street lamps (fixed here); 2. reflection noise in dark rooms; 3. occlusion behind railings
(visibility bitmask, a look change); 4. the plain orange house without weathering; 5. wide dark puddle edges.
Not a gap: black doors in day shade. Paint 0.042, stain decals bring it near 0.02, light equal to the wall (`vis.py`). Left alone, as in line 243.
Cause: every froxel sampled the same depth in a frame, so all hit or missed the lamp together, and the clamp dropped the history.
Fix: interleaved gradient noise per froxel. Alley walk: worst block 32.5 to 7.5 (`fogcmp.py`). Still point light at 12 m: 38 % to 6 % swing.
Brightness near a lamp was 29 % too low, now 3 %. Fog injection 0.147 to 0.155 ms (`fogcost.py`). Day unchanged.
Dropped: equiangular sampling (Kulla 2012), 7.5 to 5.0 for 25 more lines. No clamp at all: smoother, but lights that change would trail.
Spot lights still swing by 25 to 58 % in a still test close to the lamp (before: over 200 %).
`film_keep.py` is `film.py` with `plana_keep.exe`, for use while `plana.exe` is being built.
Then found: with its own depth per froxel a sample can lie at the camera itself (slice 0, offset 0.00003), the direction was undefined and one froxel
flashed white for one frame (still Wide view, block 672,992). All suites were green with it. Fixed in 53e746251: direction from the pixel (`PixelRay`).
Test "Evenly lit fog has no bright spots". `flash.py` finds such one-frame blocks in still films (`filmroom.py`, reflections off: `filmoff.py`).
Flashlight in fog (`flash.scene.json`): steady, so the rest of the spot light swing is left.

## Gap 2, reflection noise in dark rooms: not solved (2026-12-26 06:00 KST)
The two random numbers of a ray come from the same gradient noise, so bright rays line up in diagonals on rough walls (`room.py`, view dark).
Tried: one R2 sequence along a Hilbert curve (XeGTAO), `hk/sr_hil.slang`. Streaks gone, flicker -7 to -9 %, no GPU time, alley the same.
Dropped: at roughness 0.5, where neighbours share rays, mostly 15 to 20 % more grain (table: `grain_base.txt`, `grain_hil.txt`); the dots stay.
A hash per pixel failed earlier (round 35). Not tried: a spatiotemporal blue noise texture, which would have to be generated.
Last try 07:00 KST (`hk/sr_hil2.slang`, numbering 2x2 ray blocks above roughness 0.4): grain at roughness 0.5/0.65 +24..27 % (one case +4 %), room flicker -6..-7 %. Dropped for good.

## Physical sky (branch claude/sky-atmosphere, started 2026-12-26 06:40 KST)
Hillaire 2020. `SkyAtmosphereComponent` (HazeScale, GroundHeightM) on the Environment entity; tables in `SkyAtmosphereTables.slang`, shared maths in `SkyAtmosphere.slang`,
CPU twin for the sunlight `render/src/SkyAtmosphere.cpp`. Reference numbers: `sky/ref.py` (4 s). Scenes `sky/scenes.py`, captures `sky/shoot.py`, sheet `sky/sheet.py`.
Done: tables, sky cube, background with sun disc, sunlight colour. First captures right on the first run. Dusk at -5 degrees is purple, in the reference too.
Done since (commits efb538df7, 3da0f8261, 5098386c8): air in front of far things (table by direction from the sun and distance, 32x48x32 in one 2D texture, redrawn only with the sky),
refresh of every sky over 7 frames into a second set of cubes (a replaced sky, a cut and the first frame at once), fog lit by the irradiance cube, tables scaled by SkyTableLight = 1024
(half floats showed blocks at -9 degrees), air constants averaged over each channel's wavelengths (`sky/spectral.py`: mean log error .157 -> .032; the usual ones make dusk purple).
Old bugs found on the way: last pixel row in shadow with traced sun shadows (ReconstructViewNormal at the edge), refit scratch memory of ray structures too small (validation error).
`sky/sunfilm.py` films a moving sun (slow: largest step .28 of 255), `sky/cost.py` measures GPU ms.
To do: goldens on Linux with the edge fix, full suite, GPU cost, page for the owner, 2D cloud layer.
PR #1195 (dots + fog) opened 06:39 KST with auto-merge.
08:14 KST: dusk purple fixed (air constants averaged over each channel's wavelengths). Air in front of far things, sky light refreshed over seven frames,
flat cloud layer (`SkyClouds.slang`, CloudCoverage 0 by default, two-stream light so thick clouds stay white). Linux 1943/1944 on `5098386c8`: goldens fine, the one
failure was a thrown-away answer in my own test (fixed). Cost 1080p: +0.08 ms still, about +0.07 ms while the sun moves, clouds nothing measurable (`sky/cost.py`, `sky/refresh.py`).
origin/main with #1195 merged in (conflicts in Particles, PbrCommon, RendererGpuTypes: both sides kept). Next: full suites, captures again, page for the owner. No PR before the owner has seen it.
Gap 2 (reflection noise) closed: no gain.
09:57 KST: full suites Windows 1957/1958, Linux 1962/1963 on `a65f36c31`, goldens fine; the one failure (Env. Mixer rows moved by one) is fixed in the next commit. New main merged in.
C:\PlanaEngine updated on the owner's yes (a8cbaa77c, all local models cooked, 5/5 scenes without warnings). #1182 renamed sidecars to `<model file>.cook.json`: old names are ignored silently.
Page source: `skypage/index.html`, still needs fresh pictures.
10:35 KST: owner saw the page (artifact 6VUYf5gwBxuujVgKD8UCj5). PR branch `claude/physical-sky` (d4724e073) = sky without clouds; clouds stay on local `claude/sky-atmosphere` (74cccfef6)
until `CloudCover` of the weather work is in main. PR text: tools/pr_sky_ko.md. Push only after the owner's own word has arrived and both suites are green.
Frame cost: `perftable.py`. Alley day 2.75 ms, night 4.17, empty 0.35. The depth prepass is bound by pixels (0.47 ms at 1080p, 0.03 at 160x90), the cascades by geometry. Next: measure the prepass.
