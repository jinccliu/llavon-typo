import sys, json, math, time, numpy as np, torch
import torch.nn.functional as F
from gg import GGUF
torch.set_grad_enabled(False); torch.set_num_threads(8)
TAB=r"C:\Program Files\Llavon IME\tables"
V=json.load(open(TAB+r"\tokenizer-v2.json",encoding="utf-8")); TOK=V["tokens"]
OUT0,OUT1=32,13431
C2T={t["text"]:t["id"] for t in TOK if t["kind"]=="character" and OUT0<=t["id"]<OUT1}
O2T={t["text"]:t["id"] for t in TOK if t["kind"]=="character" and t["id"]>=OUT1}
S2T={t["text"]:t["id"] for t in TOK if t["kind"]=="syllable"}
T2C={v:k for k,v in C2T.items()}
MAP=json.load(open(TAB+r"\bopomofo_char.json",encoding="utf-8"))
def canon(r): # table key -> syllable token text: first tone unmarked, neutral tone kept as suffix
    return r.rstrip(" ")
R2C={}
for k,v in MAP.items():
    r=canon(k)
    if r in S2T:
        ids=[C2T[c] for c in v if c in C2T]
        if ids: R2C[r]=ids
BOS,MASK,START,SEP=1,10,11,5
class LM:
    def __init__(s):
        g=GGUF(r"C:\ProgramData\Llavon IME\models\b82fdf6064d9897642cc852f385f68d0114600d3\llavon-ime-v2-250m-Q4_K_M.gguf")
        w=lambda n: torch.from_numpy(g.tensor(n)).float()
        s.emb=w("token_embd.weight"); s.norm=w("output_norm.weight"); s.b=[]
        for i in range(16):
            s.b.append({k:w(f"blk.{i}.{k}.weight") for k in("attn_q","attn_k","attn_v","attn_output","attn_norm","ffn_norm","ffn_gate","ffn_up","ffn_down")})
        s.inv=1/(500000.0**(torch.arange(0,64,2).float()/64))
    @staticmethod
    def rms(x,w): return x*torch.rsqrt(x.pow(2).mean(-1,keepdim=True)+1e-5)*w
    def rope(s,x,pos):
        a=pos[:,None]*s.inv; c,sn=a.cos(),a.sin(); u,v=x[...,0::2],x[...,1::2]
        return torch.stack([u*c-v*sn,u*sn+v*c],-1).flatten(-2)
    def hidden(s,ids):
        B,L=ids.shape; x=s.emb[ids]; pos=torch.arange(L).float()
        for b in s.b:
            h=s.rms(x,b["attn_norm"])
            q=s.rope(F.linear(h,b["attn_q"]).view(B,L,16,64).transpose(1,2),pos)
            k=s.rope(F.linear(h,b["attn_k"]).view(B,L,4,64).transpose(1,2),pos).repeat_interleave(4,1)
            v=F.linear(h,b["attn_v"]).view(B,L,4,64).transpose(1,2).repeat_interleave(4,1)
            o=F.scaled_dot_product_attention(q,k,v,is_causal=True).transpose(1,2).reshape(B,L,1024)
            x=x+F.linear(o,b["attn_output"]); h=s.rms(x,b["ffn_norm"])
            x=x+F.linear(F.silu(F.linear(h,b["ffn_gate"]))*F.linear(h,b["ffn_up"]),b["ffn_down"])
        return s.rms(x,s.norm)
    def logits(s,ids,out_only=True):
        h=s.hidden(ids); return h@(s.emb[OUT0:OUT1] if out_only else s.emb).T
def ctx_ids(t): return [C2T.get(c) or O2T.get(c) or 3 for c in t]
