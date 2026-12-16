# SPDX-License-Identifier: BSD-2-Clause-Patent
import struct,bisect,re
m=open('out/kmem.bin','rb').read(); V=0xfffffff007000000
L=[l.split() for l in open('out/k.sym')]; L=[(int(x[0],16),x[-1]) for x in L if len(x)>=3 and x[0]!='U']; A=[a for a,_ in L]
fix=lambda v:0xfffffff000000000|(v&0xfffffffff)
def sym(v): v=fix(v); i=bisect.bisect_right(A,v)-1; return '%s+0x%x'%(L[i][1],v-L[i][0])
def rd(v,n):
    o=fix(v)-V; return m[o:o+n] if 0<=o<len(m)-n else b''
t=re.sub(r'\x1b\[[0-9;]*[A-Za-z]','',open('out/mon.txt',errors='replace').read()); R={int(a):int(b,16) for a,b in re.findall(r'X(\d\d)=([0-9a-f]{16})',t)}; pc=int(re.findall(r'PC=([0-9a-f]{16})',t)[-1],16)
print('PC',hex(pc),sym(pc) if pc>>63 else '','LR',sym(R[30]))
for r,v in sorted(R.items()):
    b=rd(v,200)
    if len(b)>4 and all(31<c<127 for c in b[:4]): print('  X%02d'%r,b.split(b'\0')[0][:180])
fp=R[29]
for _ in range(30):
    b=rd(fp,16)
    if len(b)<16 or fp>>40==0: break
    n,l=struct.unpack('<QQ',b); print('  ',sym(l)); 
    if n<=fp: break
    fp=n
