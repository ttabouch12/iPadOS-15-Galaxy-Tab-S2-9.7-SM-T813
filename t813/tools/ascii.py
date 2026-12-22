from PIL import Image
im=Image.open(r'D:\ios-port\logs\shot.png').convert('L'); print(im.size)
im=im.resize((64,42 if im.width<im.height else 24)); c=' .:-=+*#%@'
for y in range(im.height): print(''.join(c[im.getpixel((x,y))*9//255] for x in range(im.width)))