# SPDX-License-Identifier: BSD-2-Clause-Patent
# Decay statistics of a retain run. The runner writes its pattern below PAGE_OFF (last 4 KiB page is its own data).
# Dumps of runner v1 kept that data in the first page instead: pass "v1" as the second argument.
import sys
d=open(sys.argv[1],'rb').read(); import struct
w=struct.unpack('<%dI'%(len(d)//4),d)
def pat(i):
    v=(i*2654435761+0x59373030)&0xffffffff; return v^(v>>15)
pages=len(w)//1024
up=dn=0; ones=zeros=0; page=[0]*pages; bitpos=[0]*32; pu=[0]*pages; pd=[0]*pages
V1=len(sys.argv)>2 and sys.argv[2]=="v1"
FIRST,LAST=(1024,len(w)) if V1 else (0,len(w)-1024)
for i in range(FIRST,LAST):
    e=pat(i); x=w[i]^e; ones+=bin(e).count('1'); zeros+=32-bin(e).count('1')
    u=bin(x&~e&0xffffffff).count('1'); n=bin(x&e).count('1'); up+=u; dn+=n
    p=i//1024; page[p]+=u+n; pu[p]+=u; pd[p]+=n
    if x:
        for b in range(32):
            if x>>b&1: bitpos[b]+=1
print('0->1',up,'of',zeros,'%.2f%%'%(100*up/zeros),' 1->0',dn,'of',ones,'%.2f%%'%(100*dn/ones))
print('per 4K page, bits wrong (of 32768):',page)
print('pages mostly 0->1:',sum(1 for p in range(FIRST//1024,LAST//1024) if pu[p]>10*pd[p]),'mostly 1->0:',sum(1 for p in range(FIRST//1024,LAST//1024) if pd[p]>10*pu[p]))
print('bitpos',bitpos)
