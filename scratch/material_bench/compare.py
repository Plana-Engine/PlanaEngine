# scan-vs-shader comparison level (local only)
import sys,pathlib,shutil;sys.dont_write_bytecode=True;sys.path.insert(0,str(pathlib.Path(__file__).resolve().parents[2]/'scripts'/'content'))
import material_library as m
from material_library import entity,shot,write_canonical,cook,default_cooker
L=m.LOCAL_CONTENT;(L/'shaders').mkdir(parents=True,exist_ok=True)
shutil.copy(pathlib.Path(__file__).with_name('ProceduralConcrete.slang'),L/'shaders'/'ProceduralConcrete.slang')
C=L/'material_compare';C.mkdir(exist_ok=True);ck=default_cooker()
def mat(n,d):
    p=C/f'{n}.material.json';write_canonical(p,{'schema_version':1,**d});cook(ck,p,f'engine://material_compare/{n}')
mp=lambda b:{'metallic':1.0,'albedo_texture':f'{m.LIBRARY_KEY}/{b}/maps/tex_0_albedo','normal_texture':f'{m.LIBRARY_KEY}/{b}/maps/tex_1_normal','orm_texture':f'{m.LIBRARY_KEY}/{b}/maps/orm_mat_0'}
mat('concrete_shader',{'custom_shader':'engine://local/shaders/ProceduralConcrete.slang'})
mat('concrete_scan',mp('concrete_wall'));mat('tile_scan',mp('floor_tile'))
CMP=[('concrete_scan','engine://material_compare/concrete_scan',2.71),('concrete_shader','engine://material_compare/concrete_shader',1.0),
 ('concrete_layered',m.LIBRARY_KEY+'/concrete_wall/clean',2.71),('concrete_layered_wet','engine://material_library/concrete_wall/wet',2.71),
 ('tile_scan','engine://material_compare/tile_scan',1.9),('tile_shader',m.LIBRARY_KEY+'/ceramic_tile/white',1.0)]
for light,ev,f in(('day',14.3,m.day_lights),('indoor',7.0,m.indoor_lights)):
    es=[]
    for i,(n,k,t) in enumerate(CMP):
        x=i*14.0
        es.append(shot(f'{n}_near',[x,1.5,-1.6],[x+.15,1.35,0],ev,i==0,45.0));es.append(shot(f'{n}_full',[x,2.0,-3.2],[x,2.0,0],ev,False,45.0))
        es.append(entity('Wall_'+n,Mesh={'mesh_asset_path':'engine://primitives/box'},MaterialOverride={'material_asset_path':k,'uv_scale':[round(8/t,4),round(4/t,4)]},Transform={'position':[x,2,.05],'scale':[8,4,.1]}))
    lights=[l for l in f()][:1+len(CMP)]
    es+=lights
    (L/'scenes'/'material_compare').mkdir(parents=True,exist_ok=True)
    write_canonical(L/'scenes'/'material_compare'/f'lookdev_{light}.scene.json',{'schema_version':5,'scene_name':'material_compare_'+light,'entities':es})
