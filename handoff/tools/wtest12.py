src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
import numpy as np
E="        BindlessTextures[NonUniformResourceIndex(Material.EmissiveBindlessIndex)].Sample(Input.Uv0).rgb *\n        Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale;"
go("e_level","PbrLit.slang",E,E.replace("Sample(Input.Uv0)","SampleLevel(Input.Uv0, 0.0)"))
go("e_notex","PbrLit.slang",E,"        Material.EmissiveNitsAndNormalScale.xyz * Instance.EmissionScale;")
go("e_noscale","PbrLit.slang",E,E.replace(" * Instance.EmissionScale",""))
go("e_zero","PbrLit.slang",E,"        float3(0.0, 0.0, 0.0);")
R=lambda k:np.asarray(Image.open(f"scratch/lookdev/worm_{k}/night_plaster.png").convert("RGB")).astype(float)[250:430,800:1120]
ref=R("u_b_int")
for k in("o_base","u_e_level","u_e_notex","u_e_noscale","u_e_zero","u_q_noemis"):
  d=R(k)-ref; m=abs(d).max(2)>8; print(k,"pixels off %.2f%%"%(m.mean()*100),"mean offset",d[m].mean(0).round(1) if m.any() else "", "values",R(k)[m].mean(0).round(1) if m.any() else "", "elsewhere",abs(d[~m]).mean().round(2))
