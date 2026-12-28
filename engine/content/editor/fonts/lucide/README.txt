LucideEditorIcons.ttf
Source: Lucide 1.88.0 (https://lucide.dev, npm lucide-static@1.88.0), font/lucide.ttf.
License: ISC (LICENSE.txt). Subset to the icons the Editor uses (fontTools subset; GSUB/GPOS/GDEF deleted before subsetting, since
fontTools cannot read this font's GSUB); each icon keeps
its Lucide code point, written in content/localization as an editor.icon.* string:
play E13C, pause E12E, square E167, step-forward E3EA, eye E0BA, eye-off E0BB, search E151, box E061, folder E0D7,
scroll-text E45F, gauge E1BF, activity E038, sparkles E412, list-tree E408, sliders-horizontal E29A, globe E0E8, x E1B2,
save E14D, undo-2 E2A1, redo-2 E2A0, plus E13D, settings E154, chevron-down E06D, history E1F5, bot E1BB, user E19F,
skip-back E15F, skip-forward E160, step-back E3E9, chart-gantt E624,
move E121, rotate-cw E149, scaling E2EC, magnet E2B5,
chevron-right E06F, circle-dashed E4B0, camera E064, sun E178, lightbulb E1C2, flag E0D1, volume-2 E1AB,
video E1A5, cloud-sun E216,
circle E076, cylinder E525, cone E523, pill E3BD, rectangle-horizontal E376, triangle-right E4ED, spotlight E682,
git-branch E0E2, pipette E13B.
The play controls (play, pause, square, step-forward, step-back, skip-back, skip-forward) are solid: their inner contours are
removed after subsetting.
To add an icon: subset again from the same package with its code point added, and add its editor.icon.* string.
