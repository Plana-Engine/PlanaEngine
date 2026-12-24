import sys,os,re; os.environ.setdefault("NOP","1")
s=open("scratch/allq_gap.py").read(); s=s.replace("tmp_gap/lookdev_{d}","tmp_gap/walk_{d}")
s=s.replace("R={}; exec(src)",'''src=re.sub(r'call\\("entity_patch".*?\\}\\}\\}\\); call\\("sim_step",\\{"frames":70\\}\\)','call("sim_step",{"frames":60})',src); src=src.replace('"frames":8','"frames":8'); R={}; exec(src)''')
exec(s)
