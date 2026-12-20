# Scores llavon-typo-eval's output for given thresholds. The thresholds are
# applied here, so one run of the engine serves for all of them.
import json, pathlib, sys, collections
sys.stdout.reconfigure(encoding="utf-8")
here = pathlib.Path(__file__).resolve().parent
def load(cases="cases.jsonl", results="results_quota.jsonl"):
    rows = {}
    for line in open(here / cases, encoding="utf-8"): c = json.loads(line); rows[c["id"]] = c
    for line in open(here / results, encoding="utf-8"):
        r = json.loads(line); rows[r["id"]].update(out=r["shown"], hyp=r["hyp"], ms=r["ms"])
    missing = sum("hyp" not in r for r in rows.values())
    if missing: print(f"WARNING: {missing} cases have no result in {results}", file=sys.stderr)
    return [r for r in rows.values() if "hyp" in r]
def decide(row, margin=4.75, tail=0, tail_extra=0.0, kinds=None):
    n = len(row["readings"])
    for h in sorted(row["hyp"], key=lambda h: -h["margin"]):
        if len(h["text"]) != len(row["out"]) or h["text"][h["index"]] == row["out"][h["index"]]: continue  # as Engine::decide
        need = margin + (tail_extra if h["index"] >= n - tail else 0) + (kinds or {}).get(h["kind"], 0)
        if h["margin"] >= need: return h
    return None
def table(rows, **t):
    d = collections.defaultdict(collections.Counter)
    ref = {(r["sent"], len(r["readings"])): r["out"] for r in rows if r["group"] in ("ok", "pause")}
    for r in rows:
        h = decide(r, **t); g = r["group"]; keys = [(g, "all"), (g, r["domain"])] + ([(g, "/" + r["kind"])] if "kind" in r else []) + ([(g, "+%d" % r["later"])] if "later" in r else [])
        if g in ("ok", "pause"): res = "quiet" if h is None else ("repairs" if r["out"] != r["text"] and h["text"] == r["text"] else "false")
        else:
            clean = ref.get((r["sent"], len(r["readings"])))
            res = "missed" if h is None else "fixed" if h["index"] == r["at"] and h["reading"] == r["right"] else "fixed" if h["text"] == clean else "wrong"
            if r["out"] == clean: res = "harmless" if h is None else "harmless+hint"
        for k in keys: d[k][res] += 1
        if r["out"] != r["text"] and g == "ok": d[(g, "ime itself wrong")][res] += 1
    return d
def show(d, only=None):
    for k in sorted(d):
        if only and k[1] not in only: continue
        c = d[k]; n = sum(c.values()); print(f"{k[0]:10}{k[1]:18}{n:6}  " + "  ".join(f"{name} {v} ({100*v/n:.1f}%)" for name, v in c.most_common()))
if __name__ == "__main__":
    rows = load(); ms = sorted(r["ms"] for r in rows); print(len(rows), "cases; ms median", ms[len(ms)//2], "p99", ms[int(len(ms)*.99)], "max", ms[-1])
    show(table(rows, margin=float(sys.argv[1]) if len(sys.argv) > 1 else 6.0, kinds={"slip": 2.0}))
