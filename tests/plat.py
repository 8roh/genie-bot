#!/usr/bin/env python3
"""Small platformer levels for the Pathfinder: plat.py <dir>. steps, tower, key, lift, warp"""
import importlib.util, pathlib, sys
spec = importlib.util.spec_from_file_location("benchmark", pathlib.Path(__file__).with_name("benchmark.py"))
bm = importlib.util.module_from_spec(spec); spec.loader.exec_module(bm)
def th(id,x,y,**k): return f"1,{id},2,{x:.2f},3,{y-90:.2f}"+"".join(f",{a[1:]},{v}" for a,v in k.items())
def row(x0,x1,y): return [th(1,x,y) for x in range(x0,x1+1,30)]
def col(x,y0,y1,**k): return [th(1,x,y,**k) for y in range(y0,y1+1,30)]
def end(x,y): return [th(3600,x,y,k11=1)]
def steps(): # to the right over spikes, steps and holes
    o=[]
    for x in (315,345,615,645,675): o.append(th(8,x,105))
    for i in range(4): o+=col(915+90*i,105,105+30*i)
    o+=[th(8,x,105) for x in range(1215,1800,30)]+[th(1,x,165) for x in (1305,1425,1575,1695)]
    return o+col(2115,105,135)+end(2355,105)
def tower(): # up, a gap at the other side every time, then back to the left
    o=col(-15,105,1500)+col(705,105,1500)
    for i in range(8):
        y=165+120*i
        o+=row(15 if i%2 else 135,555 if i%2 else 675,y)+[th(8,345,y+30)]
        o.append(th(1,645 if i%2 else 45,y-60))
    return o+end(75,165+120*7+30)
LEDGE=[th(1,x,y) for x,y in ((825,135),(735,195))]+row(60,660,255)+[th(8,345,285)] # up at the right, then back to the left
def key(): # the key is on the ledge, the end is behind a door at the right
    o=col(1005,105,600,k57=5)+row(990,1300,615)+col(1305,105,600)+LEDGE
    return o+[th(1275,75,285,k80=1,k79=1),th(1611,45,900,k80=1,k77=1,k51=5,k56=0)]+end(1155,105)
def lift(): # the only way up is a block that goes up and down
    o=col(615,105,600)+[th(1,x,135,k57=7) for x in (495,525,555)]+row(630,1200,615)+[th(8,x,105) for x in range(645,1200,30)]
    for i in range(20): o.append(th(901,30+0.1*i,900,k51=7,k28=0,k29=0,k10=.1) if 0 else "")
    o=[x for x in o if x]
    o+=[th(901,45,900,k51=7,k28=0,k29=450,k10=4,k30=1,k85=2),th(1268,45,960,k51=20,k63=4.5),th(901,45,1000,k51=7,k28=0,k29=-450,k10=4,k30=1,k85=2,k62=1,k57=20),th(1268,45,1020,k51=21,k63=4.5,k62=1,k57=20),th(901,45,1060,k51=7,k28=0,k29=450,k10=4,k30=1,k85=2,k62=1,k57=21),th(1268,45,1080,k51=20,k63=4.5,k62=1,k57=21)]
    return o+end(1125,645)
def warp(): # a wall nobody gets over, the teleport is on the ledge
    return col(1005,105,1200)+LEDGE+[th(2902,75,285,k51=9),th(1764,1215,135,k57=9)]+end(1755,105)
out=pathlib.Path(sys.argv[1])
for i,f in enumerate((steps,tower,key,lift,warp)):
    (out/f"{9960+i}.lvl").write_text(bm.level(f(),1).replace("kA11,0;","kA11,0,kA22,1;"),newline="")
