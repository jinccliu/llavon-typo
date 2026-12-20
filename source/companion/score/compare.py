import sys, collections
sys.stdout.reconfigure(encoding="utf-8")
from score import load
def prepare(name):
    rows = load(results=name); ref = {(r["sent"], len(r["readings"])): r["out"] for r in rows if r["group"] in ("ok", "pause")}; out = []
    for r in rows:
        hs = sorted([h for h in r["hyp"] if len(h["text"]) == len(r["out"]) and h["text"][h["index"]] != r["out"][h["index"]]], key=lambda h: -h["margin"])
        out.append((r, hs, ref.get((r["sent"], len(r["readings"])))))
    return out
def run(P, m, slip=0.0, pick=lambda r: True):
    c = collections.Counter()
    for r, hs, clean in P:
        if not pick(r): continue
        h = next((h for h in hs if h["margin"] >= m + (slip if h["kind"] == "slip" else 0)), None); g = r["group"]
        if g in ("ok", "pause"): res = "quiet" if h is None else "repairs" if r["out"] != r["text"] and h["text"] == r["text"] else "false"
        elif r["out"] == clean: continue
        else: res = "missed" if h is None else "fixed" if (h["index"] == r["at"] and h["reading"] == r["right"]) or h["text"] == clean else "wrong"; g = g + ("*" if r["kind"] in ("miss", "extra") else "")
        c[g, res] += 1; c[g, "n"] += 1
    return c
def line(name, c):
    f = lambda g, k: 100 * c[g, k] / max(1, c[g, "n"])
    print(f"{name:26} false ok {f('ok','false'):4.1f} pause {f('pause','false'):4.1f} | typo {f('typo','fixed'):4.1f} wrong {f('typo','wrong'):4.1f} | pause-typo {f('typopause','fixed'):4.1f} wrong {f('typopause','wrong'):4.1f} | slip {f('typo*','fixed'):4.1f} wrong {f('typo*','wrong'):4.1f} | pause-slip {f('typopause*','fixed'):4.1f} wrong {f('typopause*','wrong'):4.1f}")
if __name__ == "__main__":
    B, N = prepare("results_base.jsonl"), prepare("results_quota.jsonl")
    for m in (4.5, 5.5, 6, 7, 8): line(f"base {m}", run(B, m))
    for m in (4.5, 5.5, 6, 7, 8):
        for s in (0, 1, 2, 3): line(f"slip {m} slip+{s}", run(N, m, s))
    for k in ("miss", "extra"): line(k + " 6 +1", run(N, 6, 1, lambda r: r.get("kind") == k))
