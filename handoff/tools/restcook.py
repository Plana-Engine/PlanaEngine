import sys,time,pathlib; sys.path[:0]=['scripts/content','scripts']
import fetch_city_alley as f
t=time.time(); need=[n for m in [*f.MODELS.values(),*f.GROUND_MATERIALS.values(),f.ASPHALT_SCAN,f.OUTDOOR_SKY] for n in [d[0] for d in m.downloads()]]
miss=[n for n in need if not (f.DOWNLOADS/n).exists()]; print('files needed',len(need),'missing',miss); assert not miss
f.MODELS={}; f.cook_content(pathlib.Path('build/windows-release/bin/plana_cooker.exe').resolve()); print('%.0f s'%(time.time()-t))
