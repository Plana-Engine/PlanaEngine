import json,subprocess,sys,os,numpy as np
from PIL import Image
EV=float(os.environ.get("EV","9.5")); ROOT=os.getcwd(); D="content/local/scenes/tmp_rect"; os.makedirs(D,exist_ok=True)
def ent(n,**c): return {"name":n,"components":c}
def cam(n,p,r,ev): return ent(n,Transform={"position":p,"rotation":r},Camera={"is_active":False},Exposure={"ev100":ev},PostProcess={"ao_enabled":False,"bloom_enabled":False,"color_grading_enabled":False},Projection={"far_plane_m":100.0,"fov_y_deg":50.0,"near_plane_m":0.05})
def scene(two,tilt,metal):
  rect={"intensity_lm":4000.0,"size_m":[1.2,0.8],"range_m":30.0,"two_sided":two,"volumetric_scale":0.0}
  e=[cam("Shot_Floor",[0,1.1,3.2],[-14,0,0],EV),cam("Shot_Low",[0,0.35,3.2],[-3,0,0],EV),
     ent("Env",Transform={},Environment={"sky_luminance_nits":0.0},DirectionalLight={"illuminance_lux":0.0}),
     ent("Floor",Transform={"position":[0,0,0],"scale":[10,1,10]},Mesh={"mesh_asset_path":"engine://primitives/plane"},MaterialOverride={"tint_color":[.5,.5,.5,1.]}),
     ent("Panel",Transform={"position":[0,0.75,-1.6],"rotation":[-tilt,180.0+25*0,0]},RectLight=rect)]
  json.dump({"schema_version":5,"scene_name":"rect","entities":e},open(D+"/lookdev_day.scene.json","w"))
LL="engine/render/shaders/LocalLighting.slang"; AL="engine/render/shaders/AreaLights.slang"
l0=open(LL,encoding="utf8").read(); a0=open(AL,encoding="utf8").read()
stripe=l0.replace("    PbrSurface Surface = ReceivingSurface;\n    float3 Sum = float3(0.0, 0.0, 0.0);\n    uint2 OffsetCount","    PbrSurface Surface = ReceivingSurface;\n    float Stripe = clamp(floor((P.x + 2.4) / 0.8), 0.0, 5.0); float Rs[6] = {0.1, 0.2, 0.35, 0.5, 0.7, 1.0}; Surface.Roughness = Rs[uint(Stripe)];\n    float3 Sum = float3(0.0, 0.0, 0.0);\n    uint2 OffsetCount",1); assert stripe!=l0
i=a0.index("float3 EvaluateRectLightPbr("); ref=a0[:i]+'''float3 EvaluateRectLightPbr(uint TableBindless, GpuLocalLight Light, float3 P, PbrSurface Surface) {
    float3 Sum = 0.0; float3 C = Light.PositionAndRange.xyz - P; float3 Right = Light.CookieRightAndTexture.xyz; float3 Up = cross(Right, Light.DirectionAndCosOuter.xyz);
    for (uint Y = 0; Y < 128; ++Y) for (uint X = 0; X < 128; ++X) {
        float2 S = (float2(X, Y) + 0.5) / 64.0 - 1.0; float3 D = C + Right * (S.x * Light.RectSizeAndSource.x) + Up * (S.y * Light.RectSizeAndSource.y); float D2 = dot(D, D); float3 Dir = D / sqrt(D2);
        Sum += EvaluatePbrDirectLight(Surface, Dir, float3(1,1,1) * (abs(dot(Dir, Light.DirectionAndCosOuter.xyz)) / D2));
    }
    return Sum * (4.0 * Light.RectSizeAndSource.x * Light.RectSizeAndSource.y / 16384.0);
}
'''
P=json.dumps({"auto_exposure_enabled":False,"tone_mapper":"Neutral","screen_reflection_quality":"Off","advanced_local_exposure_highlight_contrast_scale":1.0,"advanced_local_exposure_shadow_contrast_scale":1.0})
def lin(f):
  a=np.asarray(Image.open(f).convert("RGB"))/255.; a=np.where(a<=.04045,a/12.92,((a+.055)/1.055)**2.4); mn=a.min(2);x=np.where(mn>=.04,mn+.04,np.sqrt(np.maximum(mn,0)/6.25)); return (a+(x-mn)[...,None]).mean(2)
def shot(tag):
  r=subprocess.run([sys.executable,"scripts/capture/lookdev_capture.py","--exe",ROOT+"/build/windows-release/bin/plana.exe","--label","rect_"+tag,"--presets","day","--settle","16","--width","1200","--height","700","--patch","render",P,"--scene-dir","engine://local/scenes/tmp_rect"],capture_output=True,text=True,stdin=subprocess.DEVNULL); print(tag,(r.stdout+r.stderr).strip()[-300:])
if __name__=="__main__":
  try:
    open(LL,"w",encoding="utf8",newline="\n").write(stripe)
    for name,two,tilt in(("up",False,0),("tilt",True,30)):
      scene(two,tilt,0); shot(name+"_ltc")
      open(AL,"w",encoding="utf8",newline="\n").write(ref); shot(name+"_ref"); open(AL,"w",encoding="utf8",newline="\n").write(a0)
      for s in("floor","low"):
        a,b=[lin(f"scratch/lookdev/rect_{name}_{t}/day_{s}.png") for t in("ltc","ref")]; m=(b>.004)&(b<.75); m[:330 if s=='low' else 210]=False; q=a[m]/b[m]; print(name,s,"px",m.sum(),"max",round(b.max(),2),"ratio p5 %.3f med %.3f p95 %.3f"%tuple(np.percentile(q,[5,50,95])),"mean abs err %.4f of mean %.4f"%(abs(a-b)[m].mean(),b[m].mean()))
        Image.fromarray(np.concatenate([np.asarray(Image.open(f"scratch/lookdev/rect_{name}_{t}/day_{s}.png").convert("RGB")) for t in("ltc","ref")],0)).resize((800,934)).save(f"scratch/rect_{name}_{s}.png")
  finally: open(LL,"w",encoding="utf8",newline="\n").write(l0); open(AL,"w",encoding="utf8",newline="\n").write(a0)
