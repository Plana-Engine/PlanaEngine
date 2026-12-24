# KEY=VALUE,... command...: runs a command with the shader constants changed, then restores them
import sys,re,subprocess
import os
T="engine/render/shaders/"+os.environ.get("SH","TaaResolve")+".slang"; k=open(T,encoding="utf8",newline="").read(); c=k
for kv in sys.argv[1].split(","):
  a,b=kv.split("="); c,q=re.subn(rf"(static const \w+ {a} = )[^;]+;",rf"\g<1>{b};",c); assert q==1,a
try: open(T,"w",encoding="utf8",newline="").write(c); r=subprocess.run(sys.argv[2:]); 
finally: open(T,"w",encoding="utf8",newline="").write(k)
sys.exit(r.returncode)
