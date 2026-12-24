import sys; sys.path[:0]=["scripts/content","scratch/oldroad"]; import fetch_city_alley as f
if sys.argv[1]=="old":
  import city_alley_road_old as r; P=r.write_images(f.TEXTURES_DIRECTORY)
else:
  import city_alley_road as r; P=r.write_images(f.TEXTURES_DIRECTORY,f.DOWNLOADS/f.PINS["asphalt_02"]["height"][0])
for n in P: f.cook(f.default_cooker(),P[n],f"{f.TEXTURES_KEY}/{n}","--compress-textures")
