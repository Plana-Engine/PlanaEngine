s=open("scratch/allq_gap.py").read()
s=s.replace("R={}; exec(src)","src=src.replace('V.items() if not','dict(wide=V[\"wide\"],wall=([1.6,1.6,3.6],[0,-60,0]),walk=([0.9,1.6,5.5],[-4,-14,0]),far=([-0.55,1.65,-1.0],[-1,-3,0])).items() if not'); R={}; exec(src)")
exec(s)
