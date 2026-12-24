# room.py : writes test rooms (tmp_gap/room_<view>.scene.json): a sunny room with a window, a door and a dark room behind it
import json
D="content/local/scenes/tmp_gap/"; SKY=next(e for e in json.load(open("content/local/scenes/city_alley/lookdev_day.scene.json",encoding="utf8"))["entities"] if e["name"]=="SunAndSky")
WALL=[.78,.76,.72,1.]; T=.15; H=2.8
def box(n,lo,hi,c): return {"name":n,"components":{"MaterialOverride":{"tint_color":c},"Mesh":{"mesh_asset_path":"engine://primitives/box"},"Transform":{"position":[(a+b)/2 for a,b in zip(lo,hi)],"scale":[b-a for a,b in zip(lo,hi)]}}}
def prop(n,m,p,y=0.): return {"name":n,"components":{"Mesh":{"mesh_asset_path":f"engine://models/{m}"},"Transform":{"position":p,"rotation":[0.,y,0.]}}}
E=[json.loads(json.dumps(SKY))]; E[0]["components"].pop("Fog"); E[0]["components"]["Transform"]={"rotation":[-33.,72.,0.]}
X,Z,B=3.,3.,-6.5
E+=[box("Ground",(-30,-.4,-30),(30,-.2,30),[.3,.32,.22,1.]),box("Floor",(-X-T,-.2,B-T),(X+T,0,Z+T),[.42,.27,.16,1.]),box("Ceiling",(-X-T,H,B-T),(X+T,H+T,Z+T),[.85,.85,.83,1.]),
 box("West",(-X-T,0,B),(-X,H,Z),WALL),box("South",(-X-T,0,Z),(X+T,H,Z+T),WALL),box("North",(-X-T,0,B-T),(X+T,H,B),WALL),box("EastDark",(X,0,B),(X+T,H,-1.),WALL),box("EastA",(X,0,1.),(X+T,H,Z),WALL),
 box("EastLow",(X,0,-1.),(X+T,.9,1.),WALL),box("EastHigh",(X,2.2,-1.),(X+T,H,1.),WALL),box("InnerL",(-X,0,-Z-T),(.4,H,-Z),WALL),box("InnerR",(1.4,0,-Z-T),(X,H,-Z),WALL),box("InnerTop",(.4,2.05,-Z-T),(1.4,H,-Z),WALL),
 box("Mullion",(X+.05,.9,-.03),(X+.1,2.2,.03),[.9,.9,.9,1.]),box("Red",(-X,0,.8),(-X+.45,1.9,2.4),[.6,.08,.06,1.]),
 box("TableTop",(-1.0,.7,-.4),(.5,.74,.5),[.5,.33,.2,1.]),*[box(f"Leg{i}",(x,0,z),(x+.05,.7,z+.05),[.3,.2,.12,1.]) for i,(x,z) in enumerate(((-.97,-.37),(.42,-.37),(-.97,.42),(.42,.42)))],
 prop("Chair","plastic_monobloc_chair_01/mesh_0",[.9,0,1.2],150.),prop("Plant","potted_plant_02",[2.4,0,2.3]),prop("Box","cardboard_box_01/mesh_0",[-2.3,0,-2.3],20.),prop("Barrel","barrel_03/mesh_0",[-1.8,0,-5.6]),
 {"name":"Gi","components":{"GiVolume":{"half_extents_m":[3.05,1.45,4.8],"probe_spacing_m":.6},"Transform":{"position":[0,1.4,-1.75]}}}]
V={"window":([-2.6,1.55,2.6],[-5.,-50.,0.],10.),"door":([.0,1.55,2.7],[-4.,-8.,0.],10.),"dark":([-2.5,1.5,-3.6],[-6.,-40.,0.],7.),"back":([2.4,1.5,-6.1],[-4.,155.,0.],8.)}
for v,(p,r,ev) in V.items():
  cam={"name":"Cam","components":{"Camera":{},"Exposure":{"ev100":ev},"PostProcess":{"ao_enabled":True,"bloom_enabled":True,"bloom_intensity_scale":.05},"Projection":{"far_plane_m":200.,"fov_y_deg":60.,"near_plane_m":.05},"Transform":{"position":p,"rotation":r}}}
  json.dump({"schema_version":5,"scene_name":"room_"+v,"entities":[cam]+E},open(f"{D}room_{v}.scene.json","w"),indent=1)
