import struct, collections
p='bin/windows/bin/assets/songs/a-random-bambi-fantrack/chart-spam-768.fvc'
d=open(p,'rb').read()
def var(b,i):
    v=0;s=0
    while True:
        c=b[i];i+=1;v|=(c&0x7f)<<s
        if not c&0x80:return v,i
        s+=7
def svar(b,i):
    v,i=var(b,i)
    return (v>>1) ^ -(v&1),i
offs=[struct.unpack_from('<Q',d,64+8*i)[0] for i in range(181)]
cnts=collections.Counter()
examples={}
for si,off in enumerate(offs):
    r=d[off:]
    assert r[0:1]==b'H', (si,r[:4])
    j=12
    normal,j=var(r,j); dense,j=var(r,j); slots,j=var(r,j); dbytes,j=var(r,j)
    j+=2
    denseBody=r[j+slots*8:j+slots*8+dbytes]
    kind=denseBody[0]; cm=kind&0xf; flags=kind>>4
    scaleRaw=denseBody[1]
    k=11; n,k=var(denseBody,k)
    sizes=[0]*5; sizes[0],k=var(denseBody,k)
    bits=[0,8,1,4,2]
    for q in range(1,5):
        if cm & bits[q]: sizes[q]=0
        else: sizes[q],k=var(denseBody,k)
    k+=2
    metaBytes=sum({1:4,2:3,4:1,8:8}[b] for b in (1,2,4,8) if cm&b)
    ps=denseBody[k+metaBytes:k+metaBytes+sizes[0]]
    i=0
    fd,i=svar(ps,i); rows,i=var(ps,i); mode=ps[i]; i+=1
    key=(flags,cm,scaleRaw,hex(mode),normal>0)
    cnts[key]+=1
    if key not in examples:
        examples[key]=(si,n,normal,dense,rows,ps[:20].hex())
print('shard classes:')
for k,v in cnts.items(): print(v,k,'ex',examples[k])
