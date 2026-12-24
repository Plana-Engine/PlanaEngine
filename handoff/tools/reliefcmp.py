# reliefcmp.py off|on dirt : cook the alley's brick, draw the wall by day and night with everything on
import sys,json,os,shutil; sys.path.insert(0,"scripts/content"); import fetch_city_alley as f
C,mode,dirt=f.default_cooker(),sys.argv[1],float(sys.argv[2])
R=f.WALL_RELIEF
if mode=="off": f.WALL_RELIEF={}
f.cook_wall(C,f.FACTORY,"brick",dirt)
s=open("scratch/glass.py",encoding="utf8").read().replace("output_path","path").split('if __name__==')[0].replace("bin/plana.exe","bin/plana_d.exe").replace("tmp_sun/{d}","tmp_gap/q_{d}_wall").replace("range(4)","range(1)")
G={}; exec(s,G); G["V"].clear(); G["V"].update(wall=((1.6,1.6,3.6),(0.,-60.,0.)),walk=((.9,1.6,5.5),(-4.,-14.,0.)),near=((1.9,1.6,2.6),(0.,-35.,0.)))
for d in("day","night"): G["run"](f"{mode}{dirt}",d)
