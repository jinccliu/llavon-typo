# Answers of the PyTorch model for requests with literal text, fixed characters,
# overridden characters and long contexts, computed row by row without any cache.
#   python -X utf8 make_reference.py SCRATCHPAD reference_input.jsonl reference.jsonl
# The input also has the tokens of context and literal runs, as the input
# method's tokenizer gives them:
# {"context", "readings", "shown", "context_tokens", "units": [{"entry", "reading", "tokens"}]}
import sys; S, IN, OUT = sys.argv[1:4]; sys.path.insert(0, S + "/typo")
from lm import *
NB = json.load(open(S + "/tf/data/similar.json", encoding="utf-8")); m = LM()
CHECKED, KEPT, CONTEXT, ROUNDS, NOISE = 24, 4, 512, 8, 1.0

def after(tokens): return m.logits(torch.tensor([tokens]))[0]
def best(logits, reading): c = torch.tensor(R2C[reading]); return int(c[logits[c - OUT0].argmax()])
def mass(logits, reading): return float(torch.logsumexp(logits[torch.tensor(R2C[reading]) - OUT0], 0))

def analyse(context, units, shown):
    begin = [BOS] + context[-CONTEXT:]
    reading = [u["reading"] for u in units]; text = [[C2T[shown[u["entry"]]]] if u["reading"] else u["tokens"] for u in units]
    def prompt(i=-1, token=0): return begin + [START] + sum([[token] if j == i else u["tokens"] for j, u in enumerate(units)], []) + [SEP]
    flat = lambda parts: sum(parts, [])
    checked = [i for i, r in enumerate(reading) if r in NB][-CHECKED:]; found = []
    for i in checked:
        logits = after(prompt(i, MASK) + flat(text[:i]))[-1]
        for q, kind in NB[reading[i]].items(): found.append((mass(logits, q) - mass(logits, reading[i]), i, q, kind, best(logits, q)))
    found.sort(key=lambda h: -h[0]); found = found[:KEPT]
    p = prompt(); logits = after(p + flat(text)); held = {}
    for i, r in enumerate(reading):
        if not r: continue
        row = logits[len(p) - 1 + len(flat(text[:i]))]; want = best(row, r)
        if want != text[i][0]: held[i] = (want, float(row[want - OUT0] - row[text[i][0] - OUT0]) > NOISE)
    def score(parts):
        tokens = flat(parts); lp = torch.log_softmax(after(begin + tokens), -1)
        return sum(float(lp[len(begin) - 1 + j, t - OUT0]) for j, t in enumerate(tokens) if OUT0 <= t < OUT1)
    base = score(text); result = []
    for mask, i, q, kind, c in found:
        parts = [list(t) for t in text]; parts[i] = [c]; p = prompt(i, S2T[q])
        for _ in range(ROUNDS):
            logits = after(p + flat(parts)); wrong = False
            for j, r in enumerate(reading):
                if not r: continue
                want = best(logits[len(p) - 1 + len(flat(parts[:j]))], q if j == i else r)
                if want == parts[j][0] or (j != i and j in held and (held[j][1] or want == held[j][0])): continue
                parts[j] = [want]; wrong = True; break
            if not wrong: break
        out = list(shown)
        for j, r in enumerate(reading):
            if r: out[units[j]["entry"]] = T2C.get(parts[j][0])
        result.append({"mask": round(mask, 3), "margin": round(score(parts) - base, 3), "index": units[i]["entry"], "reading": q, "kind": kind, "text": "".join(out)})
    return result

with open(OUT, "w", encoding="utf-8", newline="\n") as out:
    for line in open(IN, encoding="utf-8"):
        c = json.loads(line); hyp = analyse(c["context_tokens"], c["units"], list(c["shown"]))
        out.write(json.dumps({"context": c["context"], "readings": c["readings"], "shown": c["shown"], "hyp": hyp}, ensure_ascii=False) + "\n")
        print(c["shown"], hyp[:2], file=sys.stderr)
