import subprocess,json,os,sys,glob
from PIL import Image
W=os.getcwd().replace("\\","/"); tag=sys.argv[1]; O=f"scratch/rounds/{tag}"; os.makedirs(O,exist_ok=True)
P=subprocess.Popen([W+"/build/windows-release/bin/plana_horror_sample.exe","--render","--no-validation","--no-hot-reload","--width","1280","--height","720","--frames","0","--mcp"],stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=subprocess.DEVNULL,text=True,encoding="utf8"); N=0
def call(m,a={}):
  global N; N+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":N,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    l=P.stdout.readline(); assert l,"ended"
    try: j=json.loads(l)
    except ValueError: continue
    if j.get("id")==N: return j
def shot(n,**k):
  r=call("render_capture",{"output_path":"capture/hor_tmp.png",**k}); assert "error" not in r,r
  Image.open(max(glob.glob(W+"/**/scratch/**/hor_tmp.png",recursive=True) or glob.glob(W+"/scratch/**/hor_tmp.png",recursive=True),key=os.path.getmtime)).convert("RGB").save(f"{O}/{n}.png")
try:
  call("sim_step",{"frames":240}); exec(open("scratch/horror_steps.py").read())
finally: P.kill()
