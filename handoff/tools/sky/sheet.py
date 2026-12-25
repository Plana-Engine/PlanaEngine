# sheet.py <out.jpg> <columns> <png...>: small contact sheet
import sys; from PIL import Image
c=int(sys.argv[2]); I=[Image.open(p).convert('RGB').resize((640,360),Image.LANCZOS) for p in sys.argv[3:]]; s=Image.new('RGB',(c*640,-(-len(I)//c)*360))
for i,a in enumerate(I): s.paste(a,(i%c*640,i//c*360))
s.save(sys.argv[1],quality=90)
