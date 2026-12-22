# shot.py [log] -> logs/shot.png: the picture screen_shot() (shim.c) left in the RAM log
import sys,re
from PIL import Image
f=sys.argv[1] if len(sys.argv)>1 else r'D:\ios-port\logs\runs\last.txt'
t=open(f,encoding='latin1').read(); i=t.rfind('SHOT<')
rows=[l for l in re.split(r'\r?\n',t[i:].split('>SHOT')[0])[1:] if len(l)>=512]
im=Image.new('RGB',(256,len(rows)))
for y,l in enumerate(rows):
    l=l[-512:]
    for x in range(256):
        v=(ord(l[2*x])-48)<<6|(ord(l[2*x+1])-48)
        im.putpixel((x,y),((v>>8&15)*17,(v>>4&15)*17,(v&15)*17))
im=im.rotate(int(sys.argv[2]) if len(sys.argv)>2 else 270,expand=True); im.resize((im.width*3,im.height*3)).save(r'D:\ios-port\logs\shot.png'); print(len(rows),'rows')
