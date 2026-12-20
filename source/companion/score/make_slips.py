# Cases with a missing or extra symbol (typo and typopause). Append
# cases_slip.jsonl to cases.jsonl after make_cases.py.
import json, pathlib, random, sys
here = pathlib.Path(__file__).resolve().parent; data = here.parent / "data"; R = random.Random(77)
I, M, F, T = "ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ", "ㄧㄨㄩ", "ㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ", "ˊˇˋ˙"
table = set(json.loads((data / "similar.json").read_text(encoding="utf-8")))
def split(r):
    p = ["", "", ""]
    for j, g in enumerate((I, M, F)):
        if r and r[0] in g: p[j] = r[0]; r = r[1:]
    return p, r
def miss(r):  # what is left when one symbol was not hit
    p, t = split(r); out = []
    for j in range(3):
        if p[j]: q = p[:]; q[j] = ""; s = "".join(q) + t; out += [s] if s in table else []
    return out
def extra(r):  # a symbol too many, next to one that was meant, is not modelled: any one
    p, t = split(r); return [s for j, g in enumerate((I, M, F)) if not p[j] for y in g for s in ["".join(p[:j] + [y] + p[j + 1:]) + t] if s in table]
out = open(here / "cases_slip.jsonl", "w", encoding="utf-8", newline="\n"); n = 0; sent = 0
for name in ("chat", "work", "names"):
    for line in (data / f"{name}.tsv").read_text(encoding="utf-8").splitlines():
        domain, context, text, readings = line.split("\t"); rs = readings.split(" "); sent += 1
        for kind, f, k in (("miss", miss, 3), ("extra", extra, 1)):
            places = [i for i, r in enumerate(rs) if r != "=" and f(r)]
            for i in R.sample(places, min(k, len(places))):
                typed = rs[:i] + [R.choice(f(rs[i]))] + rs[i + 1:]
                for later in (None, 0, 1, 2):
                    if later is not None and ("=" in rs or i + 1 + later >= len(rs) or i + 1 + later < 2): continue
                    cut = len(rs) if later is None else i + 1 + later; n += 1; lit = "=" in rs
                    out.write(json.dumps({"id": f"slip-{n}", "context": context, "readings": typed[:cut], "shown": text if lit else None, "convert": lit, "group": "typo" if later is None else "typopause", "domain": domain, "sent": sent, "text": text[:cut], "literal": lit, "at": i, "right": rs[i], "kind": kind, **({} if later is None else {"later": later})}, ensure_ascii=False) + "\n")
print(n)
