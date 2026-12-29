import json, subprocess, pathlib, re
meta = json.loads(subprocess.check_output(["cargo", "metadata", "--no-deps", "--format-version=1"]))
n = 0
for p in meta["packages"]:
    toml = pathlib.Path(p["manifest_path"]); text = toml.read_text(encoding="utf-8")
    src = toml.parent / "src"
    if src.is_dir() and any(re.search(r"#\[(test|cfg\(test\))\]", f.read_text(encoding="utf-8")) for f in src.rglob("*.rs")):
        continue
    for t in p["targets"]:
        kind = t["kind"][0]
        if not t["test"]: continue
        if kind in ("lib", "rlib", "proc-macro", "dylib"):
            text = text.replace("[lib]\n", "[lib]\ntest = false\n", 1) if "[lib]\n" in text else text + "\n[lib]\ntest = false\n"
        elif kind == "bin":
            head = re.search(r'\[\[bin\]\]\nname = "%s"\n' % re.escape(t["name"]), text)
            path = pathlib.Path(t["src_path"]).relative_to(toml.parent).as_posix()
            if head: text = text.replace(head[0], head[0] + "test = false\n", 1)
            else: text += f'\n[[bin]]\nname = "{t["name"]}"\npath = "{path}"\ntest = false\n'
        else: continue
        n += 1
    toml.write_text(text, encoding="utf-8")
print("no unit test program for", n, "targets")
