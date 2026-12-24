# r29h.py [exe] [tag] [views]: the horror hotel without its game code
import sys,os,json
R="games/horror_sample/content/"; exe=sys.argv[1] if len(sys.argv)>1 else "plana_d"; tag=sys.argv[2] if len(sys.argv)>2 else "hotel"
src=json.load(open(R+"scenes/horror_sample.scene.json",encoding="utf8")); keep=[]
def inline(e):
  p=json.load(open(R+"prefabs/"+e["components"]["Prefab"]["path"].split("prefabs/")[1],encoding="utf8"))
  assert len(p["entities"])==1; c=p["entities"][0]["components"]
  for k,v in e["components"].items():
    if k!="Prefab": c[k]={**c.get(k,{}),**v} if isinstance(v,dict) else v
  for k in("NavigationSurface","Collider","ReverbZone"): c.pop(k,None)
  return {"name":e["name"],"components":c}
for e in src["entities"]:
  n=e["components"].get("Prefab",{}).get("path","").split("/")[-1].split(".")[0]
  if n in("night","floor","ceiling","wall","table","emergency_light","gi_volume","wardrobe_board"): keep.append(inline(e))
cam=json.load(open(R+"prefabs/horror_sample/player_camera.prefab.json",encoding="utf8"))["entities"][0]["components"]; cam.pop("FirstPersonCamera",None); cam.pop("Saved",None)
cam["PostProcess"]["screen_effects_film_grain_strength"]=0.0
fl=next(e for e in src["entities"] if e["name"]=="Flashlight"); fl=inline(fl); fl["components"]["ChildOf"]={"parent":"Shot_Wide"}
keep+=[{"name":"Shot_Wide","components":cam},fl]
os.makedirs("content/local/scenes/tmp_hotel",exist_ok=True)
json.dump({"schema_version":src["schema_version"],"scene_name":"hotel","entities":keep},open("content/local/scenes/tmp_hotel/hotel.scene.json","w",encoding="utf8"))
s=open("scratch/glass.py",encoding="utf8").read().split('if __name__==')[0].split("\n  M=sys.argv")[0].replace("output_path","path").replace("bin/plana.exe",f"bin/{exe}.exe").replace("local/scenes/tmp_sun/{d}","local/scenes/tmp_hotel/hotel").replace("range(4)","range(1)").replace('f"scratch/glass_{d}_{v}_{mode}.png"','f"scratch/rounds/r29/{d}_{v}.png"')
G={}; exec(s,G); V=G["V"]; V.clear()
V.update(lobby=((0.,1.6,9.),(-5.,60.,0.)),lobby2=((-5.,1.6,6.8),(-5.,-120.,0.)),corridor=((-11.,1.6,5.),(-3.,-90.,0.)),dark=((3.,1.6,5.),(-3.,-90.,0.)),bar=((-2.5,1.6,2.8),(-10.,-40.,0.)),kitchen=((-15.,1.6,4.),(-8.,20.,0.)),guest=((-7.5,1.6,7.),(-5.,110.,0.)),floor=((13.,0.4,5.),(0.,0.,0.)))
if len(sys.argv)>3:
  for k in list(V):
    if k not in sys.argv[3].split(","): del V[k]
from PIL import Image
G["run"]("x",tag)
r=Image.new("RGB",(1932,552*((len(V)+1)//2)))
for i,v in enumerate(V): r.paste(Image.open(f"scratch/rounds/r29/{tag}_{v}.png").resize((960,540),1),((i%2)*972,(i//2)*552))
r.save(f"scratch/rounds/r29/{tag}.png")
