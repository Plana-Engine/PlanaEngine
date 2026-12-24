src=open("scratch/wtest2.py",encoding="utf8").read(); exec(src[:src.index('go("noambient"')])
Z="Surface.DiffuseAlbedo = float3(0.0); Surface.HighlightShare = 0.0; FinalHdr = "
go("spec","PbrLit.slang",I,Z+"PrefilteredSpecular * 0.3;"); go("gi","PbrLit.slang",I,Z+"DiffuseIrradiance * 0.1;"); go("ssr","PbrLit.slang",I,Z+"ScreenReflection.rgb * ScreenReflection.a * 0.3;"); go("w","PbrLit.slang",I,Z+"(SpecularWeight + MultiScatter) * 0.05;")
L=("spec","gi","ssr","w"); c=Image.new("RGB",(1920,1080))
for i,k in enumerate(L): c.paste(Image.open(f"scratch/lookdev/worm_u_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
c.save("scratch/worm6.png")
