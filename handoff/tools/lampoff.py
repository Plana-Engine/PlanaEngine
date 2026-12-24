# lampoff.py tag: still night view as the game draws it; the street lamp goes out after WARM frames
import subprocess,json,sys,os,glob,shutil
W=os.getcwd().replace("\\","/"); tag=sys.argv[1]; WARM=60; D=f"{W}/scratch/mvl_{tag}"; shutil.rmtree(D,ignore_errors=True)
exec("def find"+open("scratch/tooncmp.py").read().split("def find")[1].split("def shot")[0])
P=subprocess.Popen([f"{W}/build/windows-release/bin/plana_kn.exe","--render","--no-validation","--no-hot-reload","--content-root",W+"/content","--scene","engine://local/scenes/tmp_gap/lookdev_night.scene.json","--width","1920","--height","1080","--frames","0","--mcp","--write-movie",D],cwd=W,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open("scratch/lampoff.log","w"),text=True,encoding="utf8"); k=0
def call(m,a):
  global k; k+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":k,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    l=P.stdout.readline(); assert l,"closed"
    try: j=json.loads(l)
    except ValueError: continue
    if j.get("id")==k: assert "error" not in j,j; return j
try:
  q=call("world_query",{}); lamp=find(q,"StreetLamp"); print("lamp",lamp)
  call("sim_step",{"frames":WARM}); n0=len(glob.glob(D+"/*.png")); 
  call("entity_patch",{"uuid":lamp,"components":{"SpotLight":{"intensity_lm":0.0}}})
  call("sim_step",{"frames":40}); print("frames before",n0,"after",len(glob.glob(D+"/*.png")))
finally: P.kill()
