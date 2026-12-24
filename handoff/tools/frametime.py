import os,time,subprocess,sys,statistics as st,re,json
s=open("scratch/glass.py",encoding="utf8").read().split('if __name__==')[0].split("\n  M=sys.argv")[0].replace("output_path","path").replace("bin/plana.exe","bin/plana_f.exe").replace("local/scenes/tmp_sun/{d}","local/scenes/city_alley/lookdev_{d}").replace("range(4)","range(12)")
s=s.replace('S.append(c.passes(call("perf_inspect",{}),{}))','q=call("perf_inspect",{}); S.append(c.passes(q,{})); FT.append(float(re.search(r"frame_time_ms\\W+([0-9.]+)",json.dumps(q)).group(1)))').replace('print(mode,d,v,','print(mode,d,v,"FRAME %.2f passes %d"%(st.median(FT[-12:]),len(S[-1])),')
G=dict(FT=[],st=st,re=re); exec(s,G); V=G["V"]; V.clear()
V.update(wide=((-0.9,1.7,11.4),(1.19,-4.57,0.)),mid=((0.,1.6,3.),(0.,0.,0.)),back=((0.6,1.6,-11.),(0.,176.,0.)),low=((0.6,0.35,7.),(0.,8.,0.)))
for d in("night","day"): G["run"]("f",d)
