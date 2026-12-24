src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
o=keep["PbrLit.slang"]; i=o.index(I); j=o.index("    float2 Velocity = float2(2.0, 2.0);",i); T=o[i:j]
END="\n    }\n\n"; L={"dir":"FinalHdr = DirectLighting * 20.0;","amb_dir":"FinalHdr = DirectLighting + Ambient;","amb_loc":"FinalHdr = Ambient + EvaluateLocalLightsPbr(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, Surface, ScreenReflection.a);","loc":"FinalHdr = EvaluateLocalLightsPbr(Globals, Input.Position.xy, Input.CameraRelativePosition, GeomN, Surface, ScreenReflection.a);","amb":"FinalHdr = Ambient * 3.0;","amb1":"FinalHdr = Ambient;"}
for k,b in L.items(): go("p_"+k,"PbrLit.slang",T,b+END)
c=Image.new("RGB",(1920,1620))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_p_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm10.png")
