# Turns the emission of a .glb or .vrm from "times the exposure" into nits: a factor of 1.2 * 2^EV.
import struct,json,sys
f,scale=sys.argv[1],float(sys.argv[2]); b=open(f,'rb').read()
n=struct.unpack('<I',b[12:16])[0]; j=json.loads(b[20:20+n]); X='KHR_materials_emissive_strength'
for m in j['materials']:
    if any(m.get('emissiveFactor',[0])):
        e=m.setdefault('extensions',{}).setdefault(X,{}); e['emissiveStrength']=round(e.get('emissiveStrength',1)*scale,3); print(f.split('/')[-1],m['name'],e)
u=j.setdefault('extensionsUsed',[]); X in u or u.append(X)
c=json.dumps(j,ensure_ascii=False,separators=(',',':')).encode(); c+=b' '*(-len(c)%4); rest=b[20+n:]
open(f,'wb').write(b[:8]+struct.pack('<I',20+len(c)+len(rest))+struct.pack('<I',len(c))+b'JSON'+c+rest)
