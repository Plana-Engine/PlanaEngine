import re,sys
# keep "ours" of every conflict in the named files
for p in sys.argv[1:]:
    s=open(p,encoding='utf8',newline='').read()
    s=re.sub(r'<<<<<<< [^\n]*\n(.*?)=======\r?\n.*?>>>>>>> [^\n]*\n',r'\1',s,flags=re.S); open(p,'w',encoding='utf8',newline='').write(s)
