src=open("scratch/rest.py",encoding="utf8").read().split("for d in(")[0]
exec(src)
S=json.load(open("content/local/scenes/tmp_gap/lookdev_night.scene.json",encoding="utf8")); 
def sp(n,a): r=a[30:240,840:922]; m=med(r,7); print("%-30s specks %.2f%% mean %.1f"%(n,(r>m*1.6+8).mean()*100,r.mean()),flush=True)
e=E("tmp_gap/lookdev_night")
try:
  e.cam("Hero",["Wide","Hero"]); q=e.c("world_query"); sp("new cook",e.shot("leak_base",150))
  u=find(q,"CrossStreetLamp_2")
  e.c("entity_patch",uuid=u,components={"PointLight":{"cast_shadows":True}}); sp("lamp casts shadows",e.shot("leak_shadow",90))
  e.c("entity_patch",uuid=u,components={"PointLight":{"cast_shadows":False,"intensity_lm":0.0}}); sp("lamp off",e.shot("leak_off",90))
finally: e.P.kill()
