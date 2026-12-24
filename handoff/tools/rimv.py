import subprocess,os,glob,shutil,sys
from PIL import Image
T="engine/render/shaders/ToonShading.slang"; K=open(T,encoding="utf8",newline="").read(); W=os.getcwd().replace("\\","/")
A="lerp(S.BaseColor, float3(1.0, 1.0, 1.0), 0.5) *"
P="S.BaseColor / max(max(S.BaseColor.r, max(S.BaseColor.g, S.BaseColor.b)), 1e-3)"
V={"now":A,"off":"0.0 *","half":f"lerp(S.BaseColor, lerp(float3(1.0, 1.0, 1.0), {P}, 0.5), 0.5) *","hue":f"lerp(S.BaseColor, {P}, 0.5) *"}
S={"face":("engine://local/scenes/tmp_gap/face.scene.json",122),"looknight":("engine://scenes/lookdev_night.scene.json",62)}
assert K.count(A)==1
try:
  for v,r in V.items():
    open(T,"w",encoding="utf8",newline="").write(K.replace(A,r))
    for n,(s,f) in S.items():
      D="scratch/round_tmp"; shutil.rmtree(D,ignore_errors=True)
      subprocess.run([f"{W}/build/windows-release/bin/plana_arm.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene",s,"--width","1920","--height","1080","--frames",str(f),"--write-movie",D],cwd=W,capture_output=True)
      Image.open(sorted(glob.glob(D+"/*.png"))[-2]).convert("RGB").save(f"scratch/shots/rim_{n}_{v}.png")
finally: open(T,"w",encoding="utf8",newline="").write(K)
o=Image.new("RGB",(1660,1100))
for i,v in enumerate(V):
  o.paste(Image.open(f"scratch/shots/rim_face_{v}.png").crop((720,250,1060,650)).resize((410,482)),(i*415,0)); o.paste(Image.open(f"scratch/shots/rim_looknight_{v}.png").crop((560,100,860,550)).resize((410,615)),(i*415,485))
o.save("scratch/shots/rimv.png")
