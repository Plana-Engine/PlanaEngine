import sys,json; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f
from PIL import Image
D=float(sys.argv[1]); T=f.TEXTURES_DIRECTORY.parent/"tmp_pom"; T.mkdir(parents=True,exist_ok=True)
im=Image.open(f.DOWNLOADS/"modular_factory_facade/textures/modular_factory_facade_brick_diff_2k.jpg").convert("RGB"); im.putalpha(Image.open("scratch/pom/brick_h.png").getchannel("A")); q=T/"brick_albedo_h.png"
if not q.exists(): im.save(q); f.cook(f.default_cooker(),q,"engine://textures/tmp_pom/brick_albedo_h","--compress-textures")
b=json.load(open("content/local/models/modular_factory_facade/brick.material.json"))
if D>=0: b["albedo_texture"]="engine://textures/tmp_pom/brick_albedo_h"; b["custom_params"][0]=-D; b["custom_params"][1]=float(sys.argv[2])
p=T/"brick.material.json"; json.dump(b,open(p,"w")); f.cook(f.default_cooker(),p,"engine://models/modular_factory_facade/mat_4")
