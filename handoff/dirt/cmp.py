from PIL import Image
o=Image.new("RGB",(1640,1484))
for i,t in enumerate(("bumponly","stain")):
  I=lambda n:Image.open(f"scratch/shots/{t}/{n}.png").convert("RGB")
  o.paste(I("day_Wide").crop((790,170,1062,353)).resize((816,549),Image.LANCZOS),(i*824,0)); o.paste(I("day_Wall").resize((816,459),Image.LANCZOS),(i*824,555)); o.paste(I("night_Wall").resize((816,459),Image.LANCZOS),(i*824,1020))
o.save("scratch/shots/st.png")
