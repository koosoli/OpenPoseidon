# minimal PBO packer: pbopack.py <folder> <out.pbo> <prefix>
import os,sys,struct,hashlib
src,out,prefix=sys.argv[1],sys.argv[2],sys.argv[3]
files=[]
for dp,dn,fn in os.walk(src):
    for f in fn:
        full=os.path.join(dp,f); rel=os.path.relpath(full,src).replace('/','\\')
        files.append((rel,open(full,'rb').read()))
h=bytearray()
h+=b'\0'+struct.pack('<5I',0x56657273,0,0,0,0)+b'prefix\0'+prefix.encode()+b'\0'+b'\0'
for rel,data in files:
    h+=rel.encode('latin1')+b'\0'+struct.pack('<5I',0,len(data),0,0,len(data))
h+=b'\0'+struct.pack('<5I',0,0,0,0,0)
body=bytes(h)+b''.join(d for _,d in files)
body+=b'\0'+hashlib.sha1(body).digest()
open(out,'wb').write(body); print(out,len(files),len(body))
