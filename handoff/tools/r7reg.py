import sys
from PIL import Image
import numpy as np
R={"shaded road":("walk_day",(420,900,760,1060)),"far road":("walk_day",(560,640,760,700)),"sun road":("walk_day",(1250,900,1500,1060)),"stucco":("walk_day",(100,380,400,620)),"door":("walk_day",(480,430,540,680)),"metal door":("walk_day",(1470,430,1510,640)),"shutter":("walk_day",(1235,420,1280,600)),"bin":("walk_day",(370,700,500,900)),"brick shade":("walk_day",(1350,390,1420,520)),"face wall":("face",(150,250,400,600)),"face road":("face",(1350,800,1800,1050)),"night road":("walk_night",(420,900,760,1060)),"night wall":("walk_night",(100,380,400,620))}
T=["r7ref"]+sys.argv[1:]; print("%-12s"%"",*["%7s"%t for t in T])
for k,(n,b) in R.items(): print("%-12s"%k,*["%7.1f"%np.asarray(Image.open(f"scratch/rounds/{t}/{n}.png").convert("RGB").crop(b)).mean() for t in T])
