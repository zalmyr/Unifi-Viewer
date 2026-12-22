#!/bin/sh
# usage: tools/shot.sh DIR out.png
python3 - "$1" "$2" <<'P'
import socket,sys,time,os
from PIL import Image
d,o=sys.argv[1:]; s=socket.socket(socket.AF_UNIX); s.connect(d+'/mon'); time.sleep(.2); s.send(f'screendump {d}/s.ppm\n'.encode()); time.sleep(1); Image.open(d+'/s.ppm').save(o)
P
