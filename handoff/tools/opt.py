import os,sys,shutil; sys.path.insert(0,"../city-alley/scratch"); from worm import cap; from PIL import Image
V={"base":{},"slang0":{"TMP_SLANG_O":"0"},"slang3":{"TMP_SLANG_O":"3"},"noopt":{"TMP_NOOPT":"1"}}
C="build/windows-release/bin/shader_cache"
c=Image.new("RGB",(1920,1080))
for i,(k,e) in enumerate(V.items()):
  for n in("TMP_SLANG_O","TMP_NOOPT"): os.environ.pop(n,None)
  os.environ.update(e); shutil.rmtree(C,ignore_errors=True)
  cap("o_"+k,{"screen_reflection_quality":"High"})
  c.paste(Image.open(f"scratch/lookdev/worm_o_{k}/night_plaster.png").convert("RGB").crop((800,250,1120,430)).resize((960,540),0),((i%2)*960,i//2*540))
shutil.rmtree(C,ignore_errors=True); c.save("scratch/worm14.png")
