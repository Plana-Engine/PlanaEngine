import re,json,sys,glob,collections
for f in sorted(glob.glob('art/*/*.html')):
    t=open(f,encoding='utf-8').read(); u=json.loads(re.search(r'const UNIT_DATA = (\[.*?\]);\n',t,re.S)[1])
    tot=max(x['start']+x['duration'] for x in u); cpu=sum(x['duration'] for x in u)
    own=lambda x:x['name'].startswith('plana') or 'sample' in x['name'] or x['name'] in('showcase','template_3d')
    g=collections.Counter()
    for x in u:
        k=x.get('target') or ''
        g[('own ' if own(x) else 'ext ')+('test-program' if '"all"' in k and own(x) else 'unit-test' if '(test)' in k else 'bin' if 'bin' in k else 'build-script' if 'build' in k or 'run' in x.get('mode','') else 'lib')]+=x['duration']
    print(f'AN {f}: wall {tot:.0f} sum {cpu:.0f}', {k:round(v) for k,v in g.most_common()})
    if any(a in f for a in sys.argv[1:]):
        for x in sorted(u,key=lambda x:-x['duration'])[:28]: print('AN    %6.1f @%6.1f %s %s'%(x['duration'],x['start'],x['name'],x['target']))
