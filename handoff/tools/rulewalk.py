# taawalk.py <day|night> <variant,...>: last 24 frames of the walk with TAA rules switched off, in rounds/tw_<d>
import sys,subprocess,os,shutil,glob
os.chdir("C:/PlanaEngine.worktrees/lightbase"); O="C:/PlanaEngine.worktrees/rays/scratch/"; d=sys.argv[1]; A="engine/render/shaders/"
src=open(O+"taarules.py").read(); ns={"T":"TaaResolve.slang"}; exec(src[src.index("V={"):src.index("\ntry:")],{"T":"TaaResolve.slang"},ns); V={k.replace(" ","_"):v for k,v in ns["V"].items()}; r=open(O+"rules.py").read(); exec(r[r.index("REFL={"):r.index("\nV={")],{"S":"ScreenReflections.slang"},ns); V.update({k.replace(" ","_"):v for k,v in ns["REFL"].items()}); V["base"]=[]
import json,threading
import time
J=[]; N=sys.argv[2].split(","); F=int(sys.argv[3]) if len(sys.argv)>3 else 150
try:
  for n in N:
    T=A+(V[n][0][0] if V[n] else "TaaResolve.slang"); K=open(T,"rb").read(); t=K.decode("utf8")
    for _,a,b in V[n]: assert t.count(a)==1,a; t=t.replace(a,b)
    m=f"{O}tw_{d}_{n}"; shutil.rmtree(m,ignore_errors=True)
    try:
      open(T,"wb").write(t.encode("utf8"))
      p=subprocess.Popen([os.path.abspath("build/windows-release/bin/plana.exe"),"--render","--no-validation","--no-hot-reload","--content-root",os.getcwd()+"/content","--scene",f"engine://local/scenes/tmp_gap/walkc_{d}.scene.json","--width","1920","--height","1080","--frames","0","--mcp","--write-movie",m],stdin=subprocess.PIPE,stdout=open(m+".log","w"),stderr=subprocess.DEVNULL,text=True); J.append((n,m,p))
      for k,(q,a) in enumerate([("tuning_patch",{"domain":"render","patch":{"screen_reflection_quality":"High"}}),("sim_step",{"frames":F})]): p.stdin.write(json.dumps({"jsonrpc":"2.0","id":k+1,"method":q,"params":a})+"\n"); p.stdin.flush()
      s=time.time()
      while not glob.glob(m+"/*.png"): assert time.time()-s<90 and p.poll() is None,n; time.sleep(.2)
    finally: open(T,"wb").write(K)
  for n,m,p in J:
    s=time.time()
    while '"id":2' not in open(m+".log").read().replace(" ",""): assert time.time()-s<285 and p.poll() is None,n; time.sleep(.5)
    p.kill(); p.wait(); L=sorted(glob.glob(m+"/*.png"))[-25:-1]; assert len(L)==24,(n,len(L)); q=f"{O}rounds/tw_{d}"; os.makedirs(q,exist_ok=True)
    for i,f in enumerate(L): shutil.copy(f,f"{q}/{n}_{i:02d}.png")
    shutil.rmtree(m); os.remove(m+".log"); print(d,n,"ok",flush=True)
finally:
  for _,_,p in J:
    if p.poll() is None: p.kill()
