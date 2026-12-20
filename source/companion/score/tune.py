import sys, math, collections, itertools
sys.stdout.reconfigure(encoding="utf-8")
from score import load
rows = load(); ref = {(r["sent"], len(r["readings"])): r["out"] for r in rows if r["group"] in ("ok", "pause")}
def prep(r):
    n = len(r["readings"]); hs = []
    for h in r["hyp"]:
        if len(h["text"]) != len(r["out"]) or h["text"][h["index"]] == r["out"][h["index"]]: continue
        hs.append((h["margin"], h["mask"], n - 1 - h["index"], h["kind"], h["text"], h["index"], h["reading"]))
    hs.sort(key=lambda h: -h[0]); clean = ref.get((r["sent"], n)); return hs, clean
P = [(r, *prep(r)) for r in rows]
def run(need, half=None, weight=None):
    # need(h, n) -> threshold; pick = best margin above its own threshold
    c = collections.Counter()
    for r, hs, clean in P:
        if half is not None and r["sent"] % 2 != half: continue
        g = r["group"]; w = 1.0
        n = len(r["readings"]); h = next((h for h in hs if h[0] >= need(h, n)), None)
        if g in ("ok", "pause"): res = "quiet" if h is None else "repairs" if r["out"] != r["text"] and h[4] == r["text"] else "false"
        elif r["out"] == clean: continue
        else: res = "missed" if h is None else "fixed" if (h[5] == r["at"] and h[6] == r["right"]) or h[4] == clean else "wrong"
        c[g, res] += w; c[g, "n"] += w
    return c
def line(name, c):
    f = lambda g, k: 100 * c[g, k] / max(1, c[g, "n"])
    print(f"{name:34} false: ok {f('ok','false'):4.1f} pause {f('pause','false'):4.1f} | typo fixed {f('typo','fixed'):4.1f} wrong {f('typo','wrong'):4.1f} | typopause fixed {f('typopause','fixed'):4.1f} wrong {f('typopause','wrong'):4.1f}")
if __name__ == "__main__":
    for half in (0, 1):
        print("half", half)
        for m in (3, 3.5, 4, 4.75, 5.5, 6, 6.5, 7, 8, 9): line(f"margin {m}", run(lambda h, n: m, half))
    print("tail extras, all")
    for m in (4, 4.75, 5.5):
        for t0, t1 in ((0,0),(1,0),(2,0),(3,0),(2,1),(3,1.5)): line(f"m {m} last +{t0} second +{t1}", run(lambda h, n: m + (t0 if h[2] == 0 else t1 if h[2] == 1 else 0)))
    print("with mask margin: margin + a*min(mask,0) etc")
    for a in (0.1, 0.2, 0.3):
        for m in (4.75, 5.5, 6.5): line(f"m {m} - {a}*mask", run(lambda h, n: m - a * h[1]))
