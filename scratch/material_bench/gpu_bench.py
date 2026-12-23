"""GPU ms per material: gpu_bench.py <repo> <plana.exe> <out.json>; each wall fills the 1080p view. Python stdlib only."""
import json,os,subprocess,sys,statistics
root,exe,out=[os.path.abspath(a) for a in sys.argv[1:4]]
scene=os.path.join(root,'content/local/scenes/material_compare/lookdev_day.scene.json')
import uuid
sys.path.insert(0,os.path.join(root,'scripts','content'));from entity_uuid import entity_uuid
cams={e['name'][5:]:entity_uuid(e) for e in json.load(open(scene))['entities'] if e['name'].startswith('Shot_')}
REPEAT=int(os.environ.get('REPEAT','40'));W,H=os.environ.get('SIZE','1920x1080').split('x');cmds=[];marks={}
def rpc(m,p):
    cmds.append({'jsonrpc':'2.0','id':len(cmds)+1,'method':m,'params':p});return len(cmds)
rpc('sim_step',{'frames':30})
for pas in range(3):   # three passes in turn, so that clock changes hit every material alike
    for shot in cams:
        for o,u in cams.items(): rpc('entity_patch',{'uuid':u,'components':{'Camera':{'is_active':o==shot}}})
        for i in range(10): rpc('render_capture',{})
        for i in range(REPEAT//2):
            rpc('render_capture',{});marks.setdefault(shot,[]).append(rpc('perf_inspect',{}))
f=out+'.rpc.jsonl';open(f,'w').write('\n'.join(json.dumps(c) for c in cmds)+'\n')
r=subprocess.run([exe,'--render','--no-hot-reload','--width',W,'--height',H,'--content-root',os.path.join(root,'content'),'--capture-dir',os.path.dirname(out),'--scene','engine://local/scenes/material_compare/lookdev_day.scene.json','--frames','1','--rpc-file',f],capture_output=True,text=True,encoding='utf-8',errors='replace')
ans={}
for l in r.stdout.splitlines():
    try:d=json.loads(l)
    except ValueError:continue
    if 'id' in d:ans[d['id']]=d
open(out+'.log','w',encoding='utf-8').write(r.stderr[-8000:])
def gpu(d):
    s=json.dumps(d);i=s.find('"passes"')
    def find(x):
        if isinstance(x,str):
            try:x=json.loads(x)
            except ValueError:return None
        if isinstance(x,dict):
            if 'passes' in x and 'frame_time_ms' in x:return x
            for v in x.values():
                q=find(v)
                if q:return q
        if isinstance(x,list):
            for v in x:
                q=find(v)
                if q:return q
    return find(d)
res={}
for shot,ids in marks.items():
    g=[gpu(ans[i]) for i in ids if i in ans];g=[x for x in g if x]
    names={p['name'] for x in g for p in x['passes']}
    res[shot]={'frame':round(statistics.median(x['frame_time_ms'] for x in g),4),'passes':{n:round(statistics.median(p['duration_ms'] for x in g for p in x['passes'] if p['name']==n),4) for n in sorted(names)}} if g else None
json.dump(res,open(out,'w'),indent=1);print(json.dumps(res,indent=1)[:6000]);print('exit',r.returncode)
