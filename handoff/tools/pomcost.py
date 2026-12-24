import os
s=open("scratch/allq_gap.py").read().replace("tmp_gap/lookdev_{d}","tmp_pom/lookdev_{d}")
# the wall view at 2.3,1.6,3.2 replaces 'wide'
s=s.replace("R={}; exec(src)","src=src.replace('V.items() if not','dict(V,brick=([2.3,1.6,3.2],[-2,-22,0])).items() if not'); R={}; exec(src)")
exec(s)
