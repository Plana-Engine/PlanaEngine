"""python seqcmp.py <day|night> <reference> <tag> ..: error of the mean picture, and change over time."""
import sys,numpy as np
d,ref=sys.argv[1:3]; L=lambda t:np.load(f"scratch/seq/{t}_{d}.npy").astype(np.float32); r=L(ref).mean(0)
for t in sys.argv[2:]:
  a=L(t); m=a.mean(0); e=abs(m-r).max(2); s=a.std(0).max(2)
  print("%-10s mean error %.3f (>10: %d) one frame %.3f flicker %.3f (>6: %d)"%(t,((m-r)**2).mean()**.5,(e>10).sum(),((a-r)**2).mean()**.5,(s**2).mean()**.5,(s>6).sum()))
