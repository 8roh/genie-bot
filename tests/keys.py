#!/usr/bin/env python3
"""Levels where something has to be collected or clicked first: keys.py <dir>"""
import importlib.util, pathlib, sys
spec = importlib.util.spec_from_file_location("plat", pathlib.Path(__file__).with_name("benchmark.py"))
bm = importlib.util.module_from_spec(spec); spec.loader.exec_module(bm)
def th(id,x,y,**k): return f"1,{id},2,{x:.2f},3,{y-90:.2f}"+"".join(f",{a[1:]},{v}" for a,v in k.items())
def wall(x,group,id=8): return [th(id,x,y,k57=group) for y in range(105,1000,30)]
def pit(x0,x1,group): return [th(8,x,105) for x in range(x0,x1,30)]+[th(1,x,135,k57=group) for x in range(x0-30,x1+30,30)]
# two keys that take jumps, then a wall that asks for both
A=[th(1275,x,180,k80=1,k79=1) for x in (600,960)]+[th(1611,45,900,k80=1,k77=2,k51=5,k56=0)]+wall(1300,5)
# an orb that brings the bridge, through a spawn trigger and another toggle. the bridge is away since the start
B=[th(1049,16,700,k51=6,k56=0),th(1594,1700,165,k51=7,k56=1),th(1268,1000,1200,k51=8,k57=7,k62=1),th(1049,1030,1200,k51=6,k56=1,k57=8,k62=1)]+pit(1950,2300,6)
# a touched trigger counts 2 (needs a jump), a third one lies on the ground: the wall asks for 3, another one only for 1
C=[th(1817,2600,180,k11=1,k80=2,k77=2),th(1817,2900,105,k11=1,k80=2,k77=1),th(1611,46,960,k80=2,k77=3,k51=9,k56=0),th(1611,47,1020,k80=2,k77=1,k51=10,k56=0)]+wall(3200,9)+wall(3230,10)
out=pathlib.Path(sys.argv[1])
(out/"9970.lvl").write_text(bm.level(A+B+C+[th(1,3700,1005)],1),newline="")
# an orb whose door slides up (eased), one that opens after half a second, and a touched one that brings a floor over a pit
def door(x,group): return [th(1,x,y,k57=group) for y in range(105,400,30)]
D=[th(1594,600,165,k51=11,k56=1),th(901,1000,1260,k51=12,k57=11,k62=1,k28=0,k29=240,k10=.6,k30=2,k85=2)]+door(860,12)+[th(1,x,315) for x in range(700,860,30)]
E_=[th(1594,1300,165,k51=13,k56=1),th(1268,1100,1320,k51=14,k57=13,k62=1,k63=.5),th(1049,1130,1320,k51=15,k56=0,k57=14,k62=1)]+wall(1620,15)
F_=[th(901,2000,180,k11=1,k51=16,k28=-300,k29=0,k10=.5,k30=0,k85=2)]+[th(8,x,105) for x in range(2250,2520,30)]+[th(1,x,135,k57=16) for x in range(2520,2850,30)]
(out/"9971.lvl").write_text(bm.level(D+E_+F_+[th(1,x,315) for x in range(2700,3400,100)]+[th(1,3400,1005)],1),newline="")
# starts at 3, every key takes one away, at most 0 opens. and a touched one that adds 4, asked once at x 2600 for more than 3: the second one comes too late
G=[th(3619,100,900,k51=5,k478=1,k479=3,k480=0)]+[th(1275,x,180,k80=5,k78=1,k79=1) for x in (500,800,1100)]+[th(3620,1400,900,k80=5,k476=1,k477=0,k479=1,k483=0,k482=4,k51=31,k71=0),th(1049,1200,1200,k51=32,k56=0,k57=31,k62=1)]+wall(1600,32)
H=[th(3619,x,180,k11=1,k51=6,k478=1,k479=4,k480=1) for x in (2200,2800)]+[th(3620,2600,900,k80=6,k476=1,k477=0,k479=1,k483=3,k482=1,k51=33,k71=0),th(1049,2650,1200,k51=34,k56=0,k57=33,k62=1)]+wall(3000,34)
(out/"9977.lvl").write_text(bm.level(G+H+[th(1,x,315) for x in range(100,3500,100)]+[th(1,3500,1005)],1),newline="")
