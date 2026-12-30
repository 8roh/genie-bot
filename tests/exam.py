#!/usr/bin/env python3
"""Rooms with everything the simulation has to know: one mechanic, one gamemode and one kind of player (normal, mini, upside down, dual) each.

  exam.py <dir>  flat0-1.lvl, more0-1.lvl and shafts0-1.lvl (sideways, up and down)

A bot flies through them at random with noclip (--geode:genie.bot.tape without a seed), then sim_check <tape> 0 says how often the
simulation got the next tick wrong. The recorder puts the player on portals it missed, those ticks do not count.
"""
import base64, importlib.util, pathlib, random, sys
spec = importlib.util.spec_from_file_location("benchmark", pathlib.Path(__file__).with_name("benchmark.py"))
bm = importlib.util.module_from_spec(spec)
spec.loader.exec_module(bm)
P=bm.PORTAL; W=620;
def th(id,x,y,**k): # keys by number: k54=...
    return f"1,{id},2,{x:.2f},3,{y-90:.2f}"+"".join(f",{a[1:]},{v}" for a,v in k.items())
def grid(id,**k): return lambda x: [th(id,x+130+90*i,y+(i%2)*30,**k) for i in range(5) for y in (120,190,260,330,400)]
def floorpads(id): return lambda x: [th(id,x+130+75*i,92) for i in range(6)]+[th(1,x+130+90*i,255) for i in range(5)]+[th(id,x+130+90*i,272) for i in range(5)]
def roofpads(id): return lambda x: [th(1,x+110+30*i,285) for i in range(15)]+[th(id,x+130+75*i,268,k5=1) for i in range(6)]
def lane(top,extra): return lambda x: [th(1,x+130+30*i,y) for i in range(14) for y in (top,)]+[th(extra,x+130+30*i,top-15 if j else top+15) for i in range(14) for j in (0,1)] if extra else [th(1,x+130+30*i,top) for i in range(14)]
def slopes(id,w): return lambda x: [th(id,x+130+i*w*2,105+0*i,**({} if i%2==0 else {"k4":1})) for i in range(5)]+[th(id,x+130+i*w*2,300,k5=1,**({} if i%2==0 else {"k4":1})) for i in range(5)]
def moving(x):
    g=[100+int(x/W)%800]; g=g[0]; return [th(1,x+200+60*i,150,k57=g) for i in range(6)]+[th(8,x+230+60*i,150,k57=g) for i in range(5)]+[th(901,x+120,500,k51=g,k28=0,k29=90,k10=1.2,k30=1,k85=2)]
def turning(x):
    g=100+int(x/W)%800; return [th(1,x+200+60*i,150,k57=g) for i in range(6)]+[th(8,x+230+60*i,180,k57=g) for i in range(5)]+[th(1346,x+120,500,k51=g,k71=g,k68=90,k10=1.5)]
def warp(v): return lambda x: [th(1935,x+180,500,k120=v),th(1935,x+520,500,k120=1)]
def grav(v): return lambda x: [th(2066,x+180,500,k148=v),th(2066,x+520,500,k148=1)]
def gid(x): return 100+int(x/W)%800
def tele(id,**k): return lambda x: [th(id,x+200,y,**k) for y in (120,200,280,360,440)]
def orbto(id,tid): return lambda x: [th(id,x+130+80*i,y,k51=gid(x)) for i in range(4) for y in (120,200,280,360)]+[th(tid,x+500,250,k57=gid(x))]
def teltrig(x): return [th(3022,x+200,500,k51=gid(x)),th(1,x+230,240,k57=gid(x))]
def teltrigv(x): return [th(3022,x+200,500,k51=gid(x),k345=1),th(1764,x+260,300,k57=gid(x))]
def force(f,**k): return lambda x: [th(2069,x+200+90*i,y,k149=f,**k) for i in range(4) for y in (120,210,300,390)]
def rev(x): return [th(1917,x+400,500),th(1917,x+200,500,k13=1)] 
def ctrl(n): return lambda x: [th(1932,x+180,500,**{"k%d"%n:1,"k138":1,"k200":1}),th(1932,x+480,500,k138=1,k200=1)]
def follow(x): g=gid(x); return [th(1,x+260+40*i,150,k57=g) for i in range(8)]+[th(8,x+280+40*i,240,k57=g) for i in range(7)]+[th(1814,x+130,500,k51=g,k10=2,k90=.6,k91=0,k105=0)]
def folp(x): g=gid(x); return [th(1,x+300,150,k57=g),th(1347,x+130,500,k51=g,k71=g,k72=1,k73=1,k10=1,k138=1)]
def collide(x): g=gid(x); return [th(1816,x+250,y,k80=g) for y in (120,200,280,360)]+[th(1815,x+100,500,k80=g,k51=g,k56=0,k138=1)]+[th(1,x+330+30*i,200,k57=g) for i in range(5)]
def touch(x): g=gid(x); return [th(1595,x+150,500,k51=g,k82=0)]+[th(1,x+230+30*i,200,k57=g) for i in range(9)]
def scale(x): g=gid(x); return [th(1,x+230+60*i,150,k57=g) for i in range(6)]+[th(8,x+260+60*i,150,k57=g) for i in range(5)]+[th(2067,x+120,500,k51=g,k150=1.6,k151=1.6,k10=1)]
def key(id): return lambda x: [th(id,x+150+60*i,y) for i in range(6) for y in (130,220,310)]
FLAT={"yellow orb":grid(36),"blue orb":grid(84),"pink orb":grid(141),"green orb":grid(1022),"red orb":grid(1333),"black orb":grid(1330),"dash orb":grid(1704),"gravity dash orb":grid(1751),"turned dash orb":grid(1704,k6=-30),
 "spider orb":grid(3004),"toggle orb":grid(1594),"yellow pad":floorpads(35),"blue pad":floorpads(67),"pink pad":floorpads(140),"red pad":floorpads(1332),"spider pad":floorpads(3005),
 "yellow roof pad":roofpads(35),"red roof pad":roofpads(1332),"spider roof pad":roofpads(3005),"green gravity portal":grid(2926),"yellow gravity portal":grid(11),"blue gravity portal":grid(10),
 "blocks":lane(195,None),"D block":lane(195,1755),"J block":lane(195,1813),"S block":lane(195,1829),"H block":lane(195,1859),"F block":lane(195,2866),"steep slopes":slopes(289,15),"flat slopes":slopes(291,30),
 "moving blocks":moving,"turning blocks":turning,"slow time":warp(.7),"fast time":warp(1.4),"low gravity":grav(.6),"high gravity":grav(1.5),"breakable blocks":lambda x:[th(143,x+200+60*i,150+30*(i%3)) for i in range(7)],
 "speed 0.5":lambda x:[th(200,x+180,y) for y in range(110,500,40)],"speed 4":lambda x:[th(1334,x+180,y) for y in range(110,500,40)]}
MORE={"teleport portal":tele(747,k54=90),"teleport portal down":tele(747,k54=-60),"teleport orb":orbto(3027,1764),"teleport trigger":teltrig,"force field up":force(1),"force field":force(.4),"force field range":force(1,k526=1,k527=.2,k528=1.5),
 "stop jump":ctrl(540),"stop move":ctrl(541),"stop slide":ctrl(543),"stop rotation":ctrl(542),"follow player y":follow,"collision block":collide,"touch trigger":touch,"scale trigger":scale,"big slope":lambda x:[th(1338,x+200+90*i,105+30*(i%2)) for i in range(4)],"rotated slope":lambda x:[th(289,x+200+90*i,150,k6=90*i) for i in range(5)],"scaled block":lambda x:[th(1,x+200+90*i,140,k128=1.7,k129=.6) for i in range(4)],"skewed block":lambda x:[th(1,x+200+90*i,140,k131=20,k132=5) for i in range(4)],
 "turned block":lambda x:[th(1,x+200+90*i,140,k6=30*i) for i in range(4)],"saws":lambda x:[th(88,x+200+110*i,150,k6=10) for i in range(4)],"coins":key(1329),"half slab":lambda x:[th(40,x+180+30*i,170+(i%4)*15) for i in range(10)],"flipped slope":lambda x:[th(291,x+200+120*i,300,k5=1) for i in range(3)],"scaled orb":grid(36,k128=1.5,k129=1.5),"scaled pad":lambda x:[th(35,x+150+70*i,92,k128=.6,k129=2) for i in range(6)],"turned pad":lambda x:[th(35,x+150+90*i,100,k6=90*(i%4)) for i in range(5)],"one time orb":grid(141,k121=1),"black pad":floorpads(3005)}
FREE=('901','1346','1935','2066'); PLAIN=('1','8')
def turn(o,base,down): # local (x along, y) -> world
    a=o.split(','); k=dict(zip(a[::2],a[1::2])); x,y=float(k['2']),float(k['3'])+90; r=float(k.get('6',0)); f=k.get('4')=='1'
    if down: x=2500-x; r=-r; f=not f
    k['2']=f"{base+y:.2f}"; k['3']=f"{x-90:.2f}"
    if k['1'] in FREE: k['11']='1'; k['2']=f"{base+300:.2f}"
    elif k['1'] not in PLAIN: k['6']=f"{90-r:g}"; k['4']='0' if f else '1'
    return ','.join(f"{a},{b}" for a,b in k.items())

KINDS={"":[],"mini":[101],"flipped":[11],"dual":[286]}
def start(x,mode,kind,free): # every room starts with the portals that make the player what it should be
    return [th(id,x+i*15,120+k*84,**({"k13":1} if id==201 else {}),**({"k111":1} if free and id==P[mode] else {})) for i,id in enumerate([287,10,99,201,P[mode]]+KINDS[kind]) for k in range(5)]
def save(name,out,x):
    out.append(th(1,x,1005))
    (pathlib.Path(sys.argv[1])/f"{name}.lvl").write_text(bm.level(out,1),newline="")
def pick(M,kinds,seed):
    all=[(m,mode,k) for m in M for mode in P for k in kinds]
    random.Random(seed).shuffle(all)
    return all
for name,M in (("flat",FLAT),("more",MORE)):
    all=pick(M,KINDS,5)
    for part in (0,1):
        out,x=[],300.
        for m,mode,kind in all[part::2]: out+=start(x,mode,kind,False)+M[m](x); x+=W
        save(f"{name}{part}",out,x+300)
# what a trigger moves is not turned with the rest
for part in (0,1):
    all=pick([m for m in FLAT if m not in ("moving blocks","turning blocks","slow time","fast time","low gravity","high gravity")],("","flipped","mini"),part)
    out,X=[],600.
    col=lambda x,y0,y1,move,ground: [th(2900,x,y,k167=move,k166=ground,k11=1,k36=1) for y in range(y0,y1,28)]
    for shaft in range(16):
        down=shaft%2
        out+=col(X+120,1900,2900,2,3) if down else col(X+120,100,900,1,3)
        for i in range(3):
            m,mode,kind=all.pop(); x=350+i*W
            out+=[turn(o,X,down) for o in start(x,mode,kind,True)+FLAT[m](x)]
        out+=[turn(th(1,300+30*i,75),X,down) for i in range(65)]+[th(2900,x,230 if down else 2350,k167=4,k166=2,k11=1,k36=1) for x in range(int(X-400),int(X+1000),28)]
        X+=1500
    save(f"shafts{part}",out,X+3000)
