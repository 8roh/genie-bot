"""Things that happen in one tick: tight.py <dir>   9976 = walls that go or come right when somebody gets there, 9978 = teleports in the same tick"""
import importlib.util, pathlib, sys
here=pathlib.Path(__file__).parent
f=here/"benchmark.py"
spec=importlib.util.spec_from_file_location("bm",f); bm=importlib.util.module_from_spec(spec); spec.loader.exec_module(bm)
def th(id,x,y,**k): return f"1,{id},2,{x:.3f},3,{y-90:.3f}"+"".join(f",{a[1:]},{v}" for a,v in k.items())
out=pathlib.Path(sys.argv[1]); L=[]
for n in range(24):
    x=500+n*150; g=20+n; comes=n>=12; off=(n%12)*.35-1          # reaches it that much after the trigger
    kind=8 if n%2 else 1; edge=x+15+off+(3 if kind==8 else 15)   # half of its hitbox
    L.append(th(1049,x,900,k51=g,k56=int(comes)))
    if comes: L.append(th(1049,20,900+n,k51=g,k56=0))
    L+= [th(kind,edge,y,k57=g) for y in range(105,400,30)]
(out/"9976.lvl").write_text(bm.level(L+[th(1,4400,1005)],1),newline="")
T=[]
for n,(a,b) in enumerate([(1,0),(0,1),(1,1)]):   # 345 = it changes the speed too
    x=500+n*700; T+=[th(3022,x,900,k51=60+2*n,k345=a),th(3022,x,960,k51=61+2*n,k345=b),th(1764,x+100,400,k57=60+2*n),th(1764,x+160,250,k57=61+2*n)]
(out/"9978.lvl").write_text(bm.level(T+[th(1,x,600) for x in range(300,2900,100)]+[th(1,2900,1005)],1),newline="")
# 9979 = a wave through gaps with a quarter unit of room: between saws, turned blocks, and blocks that move up on the way
C=300; W=[th(660,330,105+30*n) for n in range(12)]
def shut(x,low,high,**k): # nobody gets around it
    return [th(1,x,high+15+30*n,**k) for n in range(14)]+[th(1,x,low-15-30*n,**k) for n in range(int((low-90)//30))]
for n in range(5):
    x=900+70*n; r=32.3; d=r+5+.125; W+= [th(88,x,C+d),th(88,x,C-d)]+shut(x,C-d-15,C+d+15)
for n in range(5):
    x=1700+44*n; d=21.2132+1.5+.125; W+= [th(1,x,C+d,k6=45),th(1,x,C-d,k6=45)]+shut(x,C-d-10,C+d+10)
W+=[th(901,2150,900,k51=70,k28=0,k29=60,k10=4,k30=0,k85=2)]
for n in range(8): W+=shut(2500+30*n,C-1.65,C+1.65,k57=70)
(out/"9979.lvl").write_text(bm.level(W+[th(1,x,600) for x in range(400,3200,200)]+[th(1,3200,1005)],1),newline="")
