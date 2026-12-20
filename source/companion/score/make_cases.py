# Corpus -> cases for llavon-typo-eval. Four groups:
#   ok      the sentence typed correctly
#   pause   the same, stopped after k syllables (a pause in mid-sentence)
#   typo    one syllable replaced by a similar one
#   typopause  a typo, with the pause right on it or one or two syllables later
import json, pathlib, random, sys
sys.stdout.reconfigure(encoding="utf-8")
here = pathlib.Path(__file__).resolve().parent; data = here.parent / "data"
R = random.Random(20251220)
similar = json.loads((data / "similar.json").read_text(encoding="utf-8"))
out = open(here / "cases.jsonl", "w", encoding="utf-8", newline="\n"); count = {}
def emit(group, domain, sent, context, readings, shown=None, **more):
    n = count[group] = count.get(group, 0) + 1
    out.write(json.dumps({"id": f"{group}-{n}", "context": context, "readings": readings, "shown": shown, "convert": shown is not None, "group": group, "domain": domain, "sent": sent, **more}, ensure_ascii=False) + "\n")
sent = 0
for name in sys.argv[1:] or ["chat", "work", "names"]:
    for line in (data / f"{name}.tsv").read_text(encoding="utf-8").splitlines():
        domain, context, text, readings = line.split("\t"); rs = readings.split(" "); sent += 1
        shown = text if "=" in rs else None
        # "=" takes its character from shown; convert fills in the others.
        emit("ok", domain, sent, context, rs, shown, text=text, literal="=" in rs)
        cuts = [k for k in range(2, len(rs)) if sum(r != "=" for r in rs[:k]) >= 2]
        for k in cuts: emit("pause", domain, sent, context, rs[:k], text[:k] if "=" in rs[:k] else None, text=text[:k], literal="=" in rs[:k], cut=k, total=len(rs))
        places = [i for i, r in enumerate(rs) if r != "=" and similar.get(r)]
        for i in R.sample(places, min(4, len(places))):
            # every kind that this syllable offers, once
            by_kind = {}
            for q, kind in similar[rs[i]].items(): by_kind.setdefault(kind, []).append(q)
            for kind, qs in by_kind.items():
                q = R.choice(sorted(qs)); typed = rs[:i] + [q] + rs[i + 1:]
                emit("typo", domain, sent, context, typed, text if "=" in rs else None, text=text, literal="=" in rs, at=i, right=rs[i], kind=kind, total=len(rs))
                if "=" not in rs:
                    for later in (0, 1, 2):
                        if i + 1 + later < len(rs) and i + 1 + later >= 2: emit("typopause", domain, sent, context, typed[:i + 1 + later], None, text=text[:i + 1 + later], literal=False, at=i, right=rs[i], kind=kind, later=later)
print(count)
