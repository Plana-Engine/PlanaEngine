"""Makes the close-up views from the walk scene: run gap.py first, then this from the worktree root."""
import json, pathlib, shutil
out = pathlib.Path("content/local/scenes/tmp_gap")
here = pathlib.Path(__file__).parent.parent / "sequences"
for source in here.glob("*.sequence.json"):
    shutil.copy(source, out / source.name)
for name, sequence in (("face", "face"), ("facestill", "facestill"), ("hold_day", "hold")):
    scene = json.loads((out / "walk_day.scene.json").read_text(encoding="utf8"))
    for entity in scene["entities"]:
        if entity["name"] == "Walk":
            entity["components"]["SequencePlayer"]["sequence"] = f"engine://local/scenes/tmp_gap/{sequence}.sequence.json"
    (out / f"{name}.scene.json").write_text(json.dumps(scene, indent=1), encoding="utf8")
