#!/usr/bin/env python3
"""Makes the benchmark: 100 rooms in two levels, the first 50 for one button, the others in 2 player mode. 10 grades of 5 + 5
rooms, every grade tighter and faster than the one before.

A bot flies through the empty rooms in the real game first (--geode:genie.bot.drive), then the obstacles get built around
where it went. So each room can be beaten, at 240 TPS, and nobody has to believe that: the same macro beats the finished level.

  benchmark.py rooms <dir>  empty<part>.txt (the levels), rooms<part>.txt (for the self test) and score<part>.txt (for sim_check)
  benchmark.py build <dir>  benchmark<part>.txt out of drive<part>.txt, and the same as .gmd to import into the game

The rooms in tests/benchmark/ are the ones scores are compared with. Build new ones and old scores mean nothing any more.
"""
import base64, bisect, gzip, pathlib, random, sys

# spam: a wave that clicks all the time, between slopes right next to where it flies, through portals that turn it around.
# twin: the same, but the button also flies somebody else. dual: two players on one button. trap: an easy lane that ends in a wall much later.
# versus: 2 player mode, one side is a spam room while the other one does frame perfects
# ambush: the same with a trap for the other one, who just has to do nothing to end up in the wrong lane. That is what Carmine Bullet does
KINDS = {1: ["spam", "dual", "trap", "twin", "dual"], 2: ["versus", "ambush", "ambush", "versus", "ambush"]}
PAIRS = [(a, b) for a in ("ship", "ufo", "swing", "cube", "ball", "robot") for b in ("ship", "ufo", "swing", "cube", "ball", "robot")] # below, above
random.Random(8).shuffle(PAIRS)
OTHERS = ["cube", "ufo", "ball", "ship", "robot", "swing", "wave"]
TRAPS = ["ship", "ufo", "swing", "wave"]
PORTAL = {"cube": 12, "ship": 13, "ball": 47, "ufo": 111, "wave": 660, "robot": 745, "spider": 1331, "swing": 1933}
SPEEDS = [(203, 468.0)] * 4 + [(1334, 576.0)] * 6
ROOM = [2, 1.4, 1, .7, .5, .35, .25, .18, .12, .08]              # units between the player and the spikes. the worst jump of Carmine Bullet has .2
APART = [.18, .16, .145, .13, .12, .11, .1, .09, .08, .07]       # seconds between two pillars
TRAP = [2, 2.5, 3, 3.5, 4, 5, 6, 7, 8, 10]                       # seconds until the wide lane ends in a wall
CLICK = [.1, .09, .08, .07, .06, .055, .05, .045, .04, .035]     # seconds between two turns of a spamming wave
FLIP = [.3, .26, .22, .19, .16, .14, .12, .1, .08, .06]          # seconds between two columns of portals
LANE = 240                                                       # height of the wall between two lanes
HALF = {0: 15, 1: 15, 2: 15, 3: 15, 4: 5, 5: 15, 6: 13.5, 7: 15}

def rooms(part):
    x = 400.0
    for grade in range(10):
        for place, kind in enumerate(KINDS[part]):
            speed_id, speed = SPEEDS[grade]
            turn = KINDS[part][:place].count(kind) + KINDS[part].count(kind) * grade
            below, above = {"spam": ("wave", "wave"), "dual": PAIRS[turn % len(PAIRS)], "trap": (TRAPS[turn % 4],) * 2,
                            "twin": ("wave", OTHERS[turn % 6]), "versus": ("wave", OTHERS[turn % 7])[::-1 if turn % 2 else 1], "ambush": ("wave", TRAPS[turn % 4])}[kind]
            r = dict(n=5 * grade + place + 1 + 50 * (part - 1), grade=grade, kind=kind, mode=below, above=above, trap=kind == "trap", dual=kind in ("dual", "twin", "versus", "ambush"),
                     flips=kind in ("spam", "twin", "versus", "ambush"), speed=speed, speed_id=speed_id, start=x)
            r["name"] = f"{kind} {below}" + (f" + {above}" if r["dual"] else "")
            r["mini"] = grade % 3 == 2 and kind == "dual"
            r["split"] = x + speed * .5 + 120                  # the dual portal, on the ground by then
            r["change"] = r["split"] + (speed * .5 if r["dual"] else 30)
            r["go"] = r["change"] + 30
            r["first"] = r["go"] + speed * ((.7 if above == "wave" else 1.0) if kind in ("trap", "ambush") else .3)
            r["last"] = r["first"] + speed * (TRAP[grade] if r["trap"] else 1.5 + .5 * grade if kind == "ambush" else 1.2 + .2 * grade)
            x = r["end"] = r["last"] + speed * .12 + 30
            yield r

def thing(id, x, y, **more):
    """y as the game counts it, there the ground is at 90"""
    keys = dict(flipx="4", flip="5", turn="6", text="31", on="13", wide="128", tall="129")
    return f"1,{id},2,{x:.2f},3,{y - 90:.2f}" + "".join(f",{keys[k]},{v}" for k, v in more.items())

def sides(r):
    """the players that need a way through it"""
    return range(1 + r["dual"])

def base(all):
    """everything but the obstacles"""
    out = []
    for r in all:
        for i, id in enumerate((287, 12, 10, 99)): # one player, cube, normal gravity, normal size: every room starts the same way
            out += [thing(id, r["start"] + i * 30, 130 + k * 84) for k in range(5)]
        out.append(thing(r["speed_id"], r["change"] - 60, 120, on=1))
        if r["dual"]: out.append(thing(286, r["split"], 120))
        for y, mode in ((120, r["mode"]), (360, r["above"]))[:1 + r["dual"]]:
            if r["mini"]: out.append(thing(101, r["change"] - 30, y))
            if mode != "cube": out.append(thing(PORTAL[mode], r["change"], y))
        if r["kind"] == "versus": # a wall between them
            x = r["first"] - 45
            while x < r["last"] + 30: out.append(thing(1, x, LANE)); x += 30
        if r["kind"] == "ambush": # and another one between the lanes of the second one, the upper one is shut at the end
            for y, x in ((165, r["first"] - 45), (315, r["first"] - 15)):
                while x < r["last"] + 30: out.append(thing(1, x, y)); x += 30
            out += [thing(1, x - 30, y) for y in (345, 375)]
        if r["flips"]:
            dice, x = random.Random(r["n"]), r["first"]
            rows = [120] if r["kind"] == "ambush" else [130, 214, 298, 382] if r["kind"] != "versus" else [130, 200] if r["mode"] == "wave" else [280, 350]
            while x < r["last"]:
                out += [thing(2926, x, y) for y in rows]
                x += r["speed"] * FLIP[r["grade"]] * dice.uniform(.7, 1.3)
        text = base64.urlsafe_b64encode(f"{r['n']} {r['name']}".encode()).decode()
        out.append(thing(914, r["change"], 465, text=text))
    out.append(thing(1, all[-1]["end"] + 300, 1005)) # the level goes on for a moment
    return out

def level(things, part):
    colors = "|".join(f"1_{c[0]}_2_{c[1]}_3_{c[2]}_11_255_12_255_13_255_4_-1_6_{n}_7_1_15_1_18_0_8_1" for n, c in ((1000, (70, 30, 90)), (1001, (120, 40, 90)), (1002, (255, 190, 200)), (1004, (255, 230, 235)), (1009, (90, 30, 80))))
    return f"kS38,{colors}|,kA13,0,kA15,0,kA16,0,kA14,,kA6,1,kA7,1,kA17,1,kA18,0,kS39,0,kA2,0,kA3,0,kA8,0,kA4,0,kA9,0,kA10,{part - 1},kA11,0;" + ";".join(things) + ";"

def pillar(x, ways, floor, ceiling):
    """closes everything at x but the ways: (low, high, and the same for blocks), from the bottom. blocks stay a bit further away than the spikes"""
    out, below = [], None
    for low, high, block_low, block_high in ways + [(ceiling + 99, 0, ceiling + 99, 0)]:
        if below and (below[0] < ceiling - 6 if low > ceiling else low - below[0] > 24): out.append(thing(8, x, below[0] + 6, flip=1))
        if low < ceiling and low > (below[0] + 24 if below else floor + 6): out.append(thing(8, x, low - 6))
        if below: # blocks from the lower way upwards
            y = max(below[0] + 21, below[1])
            while y + 30 <= min(low - 21, block_low) and y < ceiling: out.append(thing(1, x, y + 15)); y += 30
        else:
            y = min(low - 21, block_low)
            while y > floor: out.append(thing(1, x, y - 15)); y -= 30
        below = high, block_high
    return out

def slopes(r, way, a, b, who, free):
    """a slope over and one under every straight bit of a wave, as long as that one"""
    out, k, y = [], a, 1 + 5 * who
    while k < b:
        up = way[k + 1][y] > way[k][y]
        n = k
        while n < b and way[n][y + 1] == 4 and abs(abs(way[n + 1][y] - way[n][y]) / (way[n + 1][0] - way[n][0]) - 1) < .02 and (way[n + 1][y] > way[n][y]) == up: n += 1
        x0, y0, x1, y1 = way[k][0], way[k][y], way[n][0], way[n][y]
        if x1 - x0 >= 9:
            size, off = (x1 - x0) / 30, 2 * HALF[4] + free
            for side in (-1, 1):
                x, h = (x0 + x1) / 2, (y0 + y1) / 2 + side * off
                other = [w[6 - 5 * who] for w in way[k - 12:n + 12]] if r["dual"] else []
                if any(abs(o - h) < (y1 - y0 if up else y0 - y1) / 2 + 24 for o in other): continue
                more = {} if up == (side < 0) else {"flipx": 1}
                if side > 0: more["flip"] = 1
                out.append(thing(289, x, h, wide=f"{size:.4f}", tall=f"{size:.4f}", **more))
        k = max(n, k + 1)
    return out

def build(all, way):
    out, count = base(all), []
    xs = [w[0] for w in way]
    for r in all:
        dice = random.Random(r["n"])
        free = ROOM[r["grade"]]
        flat = {"cube": 450, "robot": 450, "ball": 330}.get(r["mode"], 390)
        ceiling = 300 if r["kind"] == "ambush" else 420 if r["dual"] else flat
        def path(x, reach, who): # lowest and highest it was while it could touch something of that width at x
            a, b = bisect.bisect_left(xs, x - reach - 19), bisect.bisect_right(xs, x + reach + 19)
            half = max(HALF[int(w[2 + 5 * who])] * (.6 if w[3 + 5 * who] else 1) for w in way[a:b])
            ys = [w[1 + 5 * who] for w in way[a:b] if abs(w[0] - x) <= reach + half + 4]
            return min(ys) - half - free, max(ys) + half + free
        n, x = 0, r["first"]
        floor = LANE + 15 if r["trap"] else 90
        while x <= r["last"]:
            ways = []
            for low, high, block_low, block_high in sorted(path(x, 3, who) + path(x, 15, who) for who in sides(r)):
                if ways and low < ways[-1][1] + 24: # not enough room for something between them
                    was = ways.pop()
                    low, high, block_low, block_high = was[0], max(high, was[1]), min(block_low, was[2]), max(block_high, was[3])
                ways.append((low, high, block_low, block_high))
            made = pillar(x, ways, floor, ceiling)
            out += made
            n += bool(made)
            x += r["speed"] * APART[r["grade"]] * dice.uniform(.85, 1.15)
        a, b = bisect.bisect_left(xs, r["first"]), bisect.bisect_right(xs, r["last"])
        if r["flips"]:
            for who in sides(r): out += slopes(r, way, a, b, who, free + EXTRA)
        if r["trap"]:
            y = min(w[1] for w in way[bisect.bisect_left(xs, r["first"] - 40):bisect.bisect_right(xs, r["last"] + 40)])
            assert y > LANE + 32, f"room {r['n']} went too low: {y}"
            at = r["first"] - 15
            while at < r["last"] + 30: out.append(thing(1, at, LANE)); at += 30
            out += [thing(1, at - 30, h) for h in range(105, LANE, 30)]
            at = r["first"] + r["speed"] * .3
            while at < r["last"] - r["speed"] * .2: # something easy in the wrong lane, so that it looks like a way
                out += [thing(1, at, 105), thing(8, at, 135)] if dice.random() < .5 else [thing(1, at, 210), thing(8, at, 180, flip=1)]
                at += r["speed"] * dice.uniform(.35, .5)
        if r["kind"] == "ambush":
            ys = [w[6] for w in way[a:b]]
            assert min(ys) >= 195 and max(ys) < 283, f"room {r['n']} left its lane: {min(ys)} {max(ys)}"
        count.append(n)
    print("pillars by room:", count, "slopes:", sum(o.startswith("1,289,") for o in out), "objects:", len(out))
    return out

EXTRA = 1 # slopes are this much further away than spikes

def steer(r, who):
    """lowest, highest and how often it changes its mind"""
    mode = (r["mode"], r["above"])[who]
    if who and r["kind"] not in ("versus", "ambush"): return 0, 0, 0
    pace = CLICK[r["grade"]] if mode == "wave" and r["flips"] else .3 - .015 * r["grade"] if mode in ("ship", "ufo", "swing") else .17 - .008 * r["grade"]
    if r["kind"] == "versus": return (*((115, 205), (275, 370))[who], pace)
    if r["kind"] == "ambush": return (*((108, 132) if not who else (205, 275) if mode == "wave" else (222, 255)), pace)
    if r["trap"]: return (*((LANE + 40, 375) if mode == "wave" else (LANE + 45, 365) if mode == "ship" else (LANE + 75, 360)), pace)
    return 120, 360, pace

if __name__ == "__main__":
    what, dir = sys.argv[1], pathlib.Path(sys.argv[2])
    for part in KINDS:
        all = list(rooms(part))
        if what == "rooms":
            (dir / f"empty{part}.txt").write_text(level(base(all), part))
            (dir / f"rooms{part}.txt").write_text("".join(f"{r['go']:.1f} {r['last'] + r['speed'] * .08:.1f} {r['n']} " + " ".join(map(str, steer(r, 0) + steer(r, 1))) + "\n" for r in all))
            (dir / f"score{part}.txt").write_text("".join(f"{r['n']} {r['start']:.1f} {r['end']:.1f} {r['mini'] * 'mini '}{r['name']}\n" for r in all))
            print(f"{all[-1]['end']:.0f} units, {sum((r['end'] - r['start']) / r['speed'] for r in all):.0f} s")
        else:
            way = [tuple(map(float, l.split())) for l in open(dir / f"drive{part}.txt")]
            made = level(build(all, way), part)
            (dir / f"benchmark{part}.txt").write_text(made)
            packed = base64.urlsafe_b64encode(gzip.compress(made.encode(), mtime=0)).decode()
            (dir / f"Genie Benchmark {part}.gmd").write_text('<?xml version="1.0"?><plist version="1.0" gjver="2.0"><dict><k>kCEK</k><i>4</i>'
                f'<k>k2</k><s>Genie Benchmark {part}</s><k>k4</k><s>{packed}</s><k>k5</k><s>8ro</s><k>k13</k><t /><k>k21</k><i>2</i><k>k16</k><i>1</i><k>k50</k><i>47</i><k>k47</k><t /></dict></plist>')
