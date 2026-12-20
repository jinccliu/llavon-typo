import sys; sys.path.insert(0,sys.argv[1]); sys.stdout.reconfigure(encoding="utf-8")
from lm import *
import random, re, pathlib, pickle
D=pathlib.Path(sys.argv[1]); ROOT=pathlib.Path(sys.argv[2]); m=LM(); R=random.Random(7)
INI="ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙ"; MED="ㄧㄨㄩ"; FIN="ㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ"; TONE="ˊˇˋ˙"
def split(r):
    i=r[0] if r[0] in INI else ""; q=r[len(i):]; md=q[0] if q and q[0] in MED else ""; q=q[len(md):]; f=q[0] if q and q[0] in FIN else ""; return [i,md,f,q[len(f):]]
ROWS=["1234567890-","qwertyuiop","asdfghjkl;","zxcvbnm,./"]; KEY=dict(zip("1qaz2wsxedcrfv5tgbyhnujm8ik,9ol.0p;/-","ㄅㄆㄇㄈㄉㄊㄋㄌㄍㄎㄏㄐㄑㄒㄓㄔㄕㄖㄗㄘㄙㄧㄨㄩㄚㄛㄜㄝㄞㄟㄠㄡㄢㄣㄤㄥㄦ")); KEY.update({"6":"ˊ","3":"ˇ","4":"ˋ","7":"˙"})
POS={KEY[c]:(x+y*0.5-(0.25 if y==2 else 0),y) for y,row in enumerate(ROWS) for x,c in enumerate(row) if c in KEY}
ADJ={a:[b for b in POS if b!=a and abs(POS[a][0]-POS[b][0])<=1.01 and abs(POS[a][1]-POS[b][1])<=1 and any(a in g and b in g for g in (INI,MED,FIN))] for a in POS}
PH=[("ㄓ","ㄗ"),("ㄔ","ㄘ"),("ㄕ","ㄙ"),("ㄣ","ㄥ"),("ㄢ","ㄤ"),("ㄋ","ㄌ"),("ㄖ","ㄌ"),("ㄈ","ㄏ")]
def neigh(r):
    p=split(r); out={}
    for t in ["",*TONE]:
        if t!=p[3]: out.setdefault("".join(p[:3])+t,"tone")
    for a,b in PH:
        for x,y in((a,b),(b,a)):
            if x in p[:3]: out.setdefault("".join(y if z==x else z for z in p[:3])+p[3],"phon")
    for j in range(3):
        for y in ADJ.get(p[j],[]): q=p[:]; q[j]=y; out.setdefault("".join(q),"key")
    return {k:v for k,v in out.items() if k in R2C and k!=r}
NB={r:neigh(r) for r in R2C}
print("平均每個讀音的相近讀音數 %.1f"%np.mean([len(v) for v in NB.values()]))
def pad(seqs):
    L=max(map(len,seqs)); return torch.tensor([s+[0]*(L-len(s)) for s in seqs])
def allowed_argmax(lg,r): c=torch.tensor(R2C[r]); return int(c[lg[c-OUT0].argmax()])
def decode_many(ctx,rows,drafts=None):
    P=[[BOS]+ctx+[START]+[S2T[r] for r in rs]+[SEP] for rs in rows]; out=[list(d) if d else [R2C[r][0] for r in rs] for rs,d in zip(rows,drafts or [None]*len(rows))]
    for _ in range(40):
        lg=m.logits(pad([p+o[:-1] for p,o in zip(P,out)])); done=True
        for b,(p,rs) in enumerate(zip(P,rows)):
            for j,r in enumerate(rs):
                a=allowed_argmax(lg[b,len(p)-1+j],r)
                if a!=out[b][j]: out[b][j]=a; done=False; break   # like the engine's draft verification
        if done: break
    return out
def lm_score(ctx,outs):
    lg=m.logits(pad([[BOS]+ctx+o[:-1] for o in outs])); r=[]
    for b,o in enumerate(outs):
        lp=torch.log_softmax(lg[b],-1); r.append(sum(float(lp[len(ctx)+j,c-OUT0]) for j,c in enumerate(o)))
    return r
def analyse(ctx,rs,k=4):
    c0=decode_many(ctx,[rs])[0]; pre=[BOS]+ctx+[START]; sy=[S2T[r] for r in rs]
    lg=m.logits(pad([pre+sy[:i]+[MASK]+sy[i+1:]+[SEP]+c0[:i] for i in range(len(rs))])); hyp=[]
    for i,r in enumerate(rs):
        lp=torch.log_softmax(lg[i,len(pre)+len(rs)+i],-1); own=float(torch.logsumexp(lp[torch.tensor(R2C[r])-OUT0],0))
        for q,kind in NB[r].items():
            c=torch.tensor(R2C[q]); v=lp[c-OUT0]; hyp.append((float(torch.logsumexp(v,0))-own,i,q,kind,int(c[v.argmax()])))
    hyp.sort(reverse=True); hyp=hyp[:k]
    rows=[rs[:i]+[q]+rs[i+1:] for _,i,q,_,_ in hyp]; dec=decode_many(ctx,rows,[c0[:i]+[c]+c0[i+1:] for _,i,_,_,c in hyp])
    s=lm_score(ctx,[c0]+dec)
    return "".join(T2C[x] for x in c0),[(h[0],s[j+1]-s[0],h[1],h[2],h[3],"".join(T2C[x] for x in dec[j])) for j,h in enumerate(hyp)]
C2R={}
for r,cs in R2C.items():
    for j,c in enumerate(cs): C2R.setdefault(T2C[c],[]).append((j,r))
def readings(t,ctx):
    rs=[]
    for c in t:
        if c not in C2R: return None
        rs.append(sorted(C2R[c])[0][1])
    for _ in range(6):
        o="".join(T2C[x] for x in decode_many(ctx,[rs])[0])
        if o==t: return rs
        i=next(i for i in range(len(t)) if o[i]!=t[i]); opts=[r for _,r in sorted(C2R[t[i]])]; k=opts.index(rs[i])+1
        if k>=len(opts): return None
        rs[i]=opts[k]
    return None
