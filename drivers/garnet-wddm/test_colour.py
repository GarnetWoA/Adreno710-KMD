"""Small scalar check of the emitted IR3 subset. No scheduling/cache model."""
from pathlib import Path
import ctypes, random, re, sys
from ctypes import c_int32
from operator import add, mul, and_, or_, lshift, rshift

text=Path(sys.argv[1]).read_text().split('};')[0]
code=[int(x,16) for x in re.findall('0x[0-9a-f]{8}',text)]
ops={0x46d0:lshift,0x46f0:rshift,0x4210:add,0x4610:mul,0x4390:and_,0x43b0:or_,
     0x4710:lambda a,b:c_int32(a).value>>b,0x4330:lambda a,b:max(c_int32(a).value,b),0x42f0:min}
def check(x,y,p):
    r={192:x//4,193:y//8,0:x%4,1:y%8}
    src=0xc1200000+y*5120+4*x
    dst=0xc5200000+y*4880+4*x
    mem={src:p}
    b,g,red=p&255,p>>8&255,p>>16&255
    for k,j in enumerate([b,g,red]):
        for c,part in enumerate([[0, -j, j], [j, j, j], [0,0,0]][k]):
            mem[0xca001000+k*4096+j*16+c*4]=(part<<16)&0xffffffff
    for c,j in enumerate([g,max(0,g-b),g+b]):
        mem[0xca004000+c*16384+min(4095,j*16)*4]=min(255,j)
    stores=[]
    for lo,hi in zip(code[::2],code[1::2]):
        d=hi&255
        if hi==0x03000000: break
        if hi<0x10000: continue
        if hi&0xffffff00==0x204cc000: r[d]=lo; continue
        if hi>>16==0xc006:
            a=(lo>>14)&255
            assert not r[a+1]
            for i in range(lo>>24): r[d+i]=mem[r[a]+i*4]
            continue
        if hi==0xc0c60d00 and lo==0x01800010:
            assert not r[7]
            stores.append((r[6],r[8]))
            continue
        arg=lo>>16
        r[d]=ops[(hi>>16)&~0x1000](r[lo&255],arg&255 if arg&0x2000 else r[arg])&0xffffffff
    assert stores==[(dst,(p&0xff000000)|g|max(0,g-b)<<8|min(g+b,255)<<16)]
for x in [0,1,3,4,1219]:
    for y in [0,7,8,2711]:
        for p in [0,0xffffffff,0x91234567,0x7334ed22,0x1122ffaa]: check(x,y,p)
print('IR3 scalar model: 100 vectors PASS')

"""Second argument: display.c as a library. The words of scaled.asm against dp_scale_part(), pixel by pixel, and their delay slots."""
if len(sys.argv) > 2:
    text=Path(sys.argv[1]).with_name('scaled_words.h').read_text() if len(sys.argv) < 4 else Path(sys.argv[3]).read_text()
    part=lambda n: [int(x,0) for x in re.search(n+r'\[\] = \{(.*?)\}',text,re.S).group(1).replace('\n',' ').split(',') if x.strip()]
    lib=ctypes.CDLL(sys.argv[2])
    U=ctypes.c_uint32
    class Fb(ctypes.Structure): _fields_=[('map',ctypes.c_void_p),('width',U),('height',U),('pitch',U)]
    class Image(ctypes.Structure): _fields_=[('address',ctypes.c_uint64),('bytes',ctypes.c_uint64)]+[(n,U) for n in ('width','height','pitch','stamp','epoch')]
    class Scale(ctypes.Structure): _fields_=[('step',U*2),('start',U*2),('last',U*2),('pitch',U),('height',U),('colour',ctypes.c_int)]
    ops.update({0x42d0:min,0x4250:lambda a,b:a-b})
    ops[0x4610]=lambda a,b:(a&0xffffff)*(b&0xffffff)
    ops[0x42f0]=lambda a,b:min(c_int32(a).value,c_int32(b).value)
    def operand(r,x):
        return x&0x7ff if x&0x2000 else r[x&255]
    def run(code,x,y,load):
        """Straight line. An ALU result needs 3 slots before an ALU reader, 6 before a load or store; a loaded one needs (sy)."""
        r={192:x//4,193:y//8,0:x%4,1:y%8}
        ready,loading,busy,t,stores={},set(),set(),0,[]
        def read(k,wait):
            assert k not in loading and t>ready.get(k,-9)+wait, (t,k)
            return r[k]
        def write(k,v):
            assert k not in loading and k not in busy, (t,k)
            r[k]=v&0xffffffff; ready[k]=t
        for lo,hi in zip(code[::2],code[1::2]):
            d=hi&255
            if hi==0x03000000: return stores
            if hi<0x10000:
                t+=(hi>>8&7)+1
                continue
            if hi>>16!=0xc006 and hi>>16!=0xc0c6 and hi>>28==5: # (sy)
                hi-=0x10000000
                loading.clear(); busy.clear()
            if hi&0xffffff00==0x204cc000: write(d,lo)
            elif hi>>16==0xc006:
                a=lo>>14&255
                assert not read(a+1,6)
                at=read(a,6)
                busy|={a,a+1}
                for i in range(lo>>24): r[d+i]=load(at+4*i); loading.add(d+i)
            elif hi==0xc0c60d00 and lo==0x01800010:
                assert not read(7,6)
                stores.append((read(6,6),read(8,6)))
            else:
                v=[]
                for src in (lo&0xffff,lo>>16):
                    if not src&0x2000: read(src&255,3)
                    v.append(operand(r,src))
                write(d,ops[hi>>16](*v))
            t+=1
        assert 0
    rnd=random.Random(1)
    vectors=0
    for w,h in [(1080,2400),(720,1600)]:
        pitch=(w*4+255)&~255
        fb,image,scale=Fb(None,1220,2712,4880),Image(0,pitch*h,w,h,pitch,0,0),Scale()
        assert lib.dp_scale(ctypes.byref(scale),ctypes.byref(fb),ctypes.byref(image))==1
        source=(U*(pitch//4*h))(*[rnd.getrandbits(32) for _ in range(pitch//4*h)])
        patched=part('scaled_code')
        for at,v in zip(part('scaled_at'),[*[f[k] for k in (0,1) for f in (scale.step,scale.start,scale.last)],pitch],strict=True): patched[at]=v
        stop=int(re.search(r'SCALED_STOP (\d+)',text).group(1))
        plain=list(patched)
        plain[stop:stop+4]=part('scaled_stop')
        for x,y in [(x,y) for x in (0,1,3,4,609,1218,1219) for y in (0,1,7,8,1355,2710,2711)]+[(rnd.randrange(1220),rnd.randrange(2712)) for _ in range(600)]:
            want=U()
            lib.dp_scale_part(ctypes.byref(scale),source,x,y,1,ctypes.byref(want))
            def pixel(a):
                a-=0xc1200000
                assert 0<=a<pitch*h and a%pitch<w*4, 'read outside the source'
                return source[a//4]
            assert run(plain,x,y,pixel)==[(0xc5200000+y*4880+4*x,want.value)], (w,x,y)
            def tables(a): # red and blue swapped, green inverted
                if a<0xca000000: return pixel(a)
                a-=0xca001000
                if a<0x3000:
                    k,j,c=a>>12,a>>4&255,a>>2&3
                    return j<<16 if c==2-k else 0
                j=(a-0x3000>>2&4095)>>4
                return 255-j if (a-0x3000)>>14==1 else j
            p=want.value
            want=p&0xff000000 | (p&255)<<16 | (255-(p>>8&255))<<8 | p>>16&255
            assert run(patched,x,y,tables)==[(0xc5200000+y*4880+4*x,want)], (w,x,y)
            vectors+=2
    print(f'scaled IR3 = CPU: {vectors} vectors PASS')
