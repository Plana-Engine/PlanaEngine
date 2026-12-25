# pages.py <root> <out dir> : the showcase's 3D pages, each through its own camera
import subprocess,json,sys,os,glob,shutil
R,O=os.path.abspath(sys.argv[1]),os.path.abspath(sys.argv[2]); os.makedirs(O,exist_ok=True)
P=subprocess.Popen([R+"/build/windows-release/bin/plana_showcase.exe","--render","--no-validation","--no-hot-reload","--scene","game://scenes/ui_showcase.scene.json","--width","1280","--height","720","--frames","0","--mcp"],cwd=R,stdin=subprocess.PIPE,stdout=subprocess.PIPE,stderr=open(O+"/err.log","w"),text=True,encoding="utf8"); n=0
def call(m,a):
  global n; n+=1; P.stdin.write(json.dumps({"jsonrpc":"2.0","id":n,"method":m,"params":a})+"\n"); P.stdin.flush()
  while True:
    j=P.stdout.readline(); assert j,open(O+"/err.log",encoding="utf8",errors="replace").read()[-1500:]
    try: j=json.loads(j)
    except ValueError: continue
    if j.get("id")==n: assert "error" not in j,j; return j["result"]
try:
  call("sim_step",{"frames":60})
  call("world_send_request",{"type":"UiActionRequest","fields":{"action":"ui_showcase.close_menu"}})
  for k in range(12):
    call("sim_step",{"frames":240}); call("render_capture",{"path":"capture/p.png"})
    p=max(glob.glob(R+"/**/captures/p.png",recursive=True),key=os.path.getmtime); shutil.copy(p,f"{O}/{k:02d}.png")
    call("world_send_request",{"type":"UiActionRequest","fields":{"action":"ui_showcase.next_page"}})
  for h in (1,2):
    call("world_send_request",{"type":"UiActionRequest","fields":{"action":"ui_showcase.choose_page","item":10}}); call("sim_step",{"frames":60})
    call("world_send_request",{"type":"UiActionRequest","fields":{"action":"ui_showcase.select_hero","item":h}}); call("sim_step",{"frames":240}); call("render_capture",{"path":"capture/p.png"})
    p=max(glob.glob(R+"/**/captures/p.png",recursive=True),key=os.path.getmtime); shutil.copy(p,f"{O}/hero{h}.png")
finally: P.kill()
