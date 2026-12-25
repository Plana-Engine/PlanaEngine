# fm2.py <rounds folder> <names> : flickm without its slow search: camera barely moves per frame, so blocks search +-6 px on a coarse grid
import re; s=open('scratch/flickm.py').read(); s=s.replace('range(-10,11)','range(-6,7)').replace('range(-22,23)','range(-8,9)'); exec(s)
