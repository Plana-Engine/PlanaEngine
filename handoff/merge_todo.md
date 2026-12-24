# When main is merged (after #1095)
- #1108 campfire: content/models/campfire wood/coal have unitless emissive strengths 2 and 2.5 (scripts/content/generate_campfire_model.py).
  Convert to nits in model and script so the picture stays the same at the scene's own exposure; compare before/after, still and moving.
  Keep its two shadow-casting point lights. Check every other emissive value new in main the same way, effects included.
- #1105: drop local copies of CeramicTile/LayeredSurface, rerun scripts/content/material_library.py, compare alley walls with the page picture.
- APPROVED 2026-12-24 02:53 UTC ("네 가지 모두 넣기"): hair rim, arms 8 degrees, 4096 lamp atlas + smooth filter, sun shadow filter 1.0.
  Re-record exactly lookdev_day_medium, _fxaa, _taa, lookdev_night_face, cli_point_shadow, once, on the bundle's final commit after
  main is merged; compare with the page; stop and tell the coordinator if they differ visibly or any other golden moves. Tolerances stay.
  The 3 test values are done (49c0171a2).
- APPROVED 2026-12-24 04:26 UTC (card, option 2): far side shade 15cd593ed, FarSideShadowRatio 0.35, in bundle B with its test. Four of the
  five goldens above change with it (not cli_point_shadow); page section 15 shows the look. Still one recording for all.
- 549d402dc (rough reflections, High only) belongs to bundle A with the probe relight.
- The auto-exposure worktree and the push branch were cleaned up after #1092; make both anew from origin/main.
- Coordinator 02:29Z: once #1095 is in main and bundle A is rebased and tested, push bundle A to claude/project-thread-jz0gra WITHOUT a PR
  (first check that a push alone starts no CI run) and send the coordinator the commit id (another job needs the custom surface prepass fix).
- Coordinator 04:43Z: the eye/brow-behind-hair PR has to be in main before bundle B's goldens are recorded (it re-records lookdev_night_face
  and moves lookdev_day_medium* around the eyes). Compare first: outside eyes and brows only approved changes; at the eyes that PR's look.
  Expect a conflict in ToonShading.slang, keep both. Not in main when B is ready: tell the coordinator before recording.
- Coordinator 05:11Z (replaces 02:29Z): bundles are ported locally (next-bundle-a, -b, -c); do not push them as branches, no PR (about 12-26).
  Record no goldens yet. Tell the coordinator the commit of bundle A inside the keep-alive history once it passes.
- Done in the port: campfire nits (116, 145), wall stains in scripts/content/city_alley_stains.py.
