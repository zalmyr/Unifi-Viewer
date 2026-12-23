"""Unpack partitions from an Android update zip: payload.py UPDATE.zip OUTDIR system[,vendor]"""
import sys,struct,zipfile,bz2,lzma,hashlib,mmap
def pb(b):
    i=0;o={}
    def vi():
        nonlocal i; r=s=0
        while 1:
            c=b[i];i+=1;r|=(c&127)<<s;s+=7
            if c<128:return r
    while i<len(b):
        k=vi();w=k&7
        if w==0:v=vi()
        elif w==2:n=vi();v=b[i:i+n];i+=n
        elif w==5:v=b[i:i+4];i+=4
        elif w==1:v=b[i:i+8];i+=8
        o.setdefault(k>>3,[]).append(v)
    return o
z,out,want=sys.argv[1],sys.argv[2],sys.argv[3].split(',')
zi=zipfile.ZipFile(z).getinfo('payload.bin'); assert zi.compress_type==0
f=open(z,'rb'); f.seek(zi.header_offset+26); a,b=struct.unpack('<HH',f.read(4)); base=zi.header_offset+30+a+b
f.seek(base); h=f.read(24); assert h[:4]==b'CrAU'; ver,ms=struct.unpack('>QQ',h[4:20]); ss=struct.unpack('>I',h[20:24])[0]
m=pb(f.read(ms)); data=base+24+ms+ss; bs=m.get(3,[4096])[0]
for p in m[13]:
    p=pb(p); n=p[1][0].decode(); inf=pb(p[7][0]); print(n,inf[1][0],inf[2][0].hex()[:16],flush=True)
    if n not in want: continue
    o=open(f'{out}/{n}.img','wb'); o.truncate(inf[1][0])
    for q in p[8]:
        q=pb(q); t=q[1][0]; 
        if t in(6,7): continue
        f.seek(data+q.get(2,[0])[0]); d=f.read(q[3][0])
        d={0:lambda d:d,1:bz2.decompress,8:lzma.decompress}[t](d); i=0
        for e in q[6]:
            e=pb(e); l=e[2][0]*bs; o.seek(e.get(1,[0])[0]*bs); o.write(d[i:i+l]); i+=l
    o.close()
