import json, subprocess
print(*(p["name"] for p in json.loads(subprocess.check_output(["cargo", "metadata", "--no-deps", "--format-version=1"]))["packages"]))
