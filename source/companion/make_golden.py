import sys; S=sys.argv[1]; sys.argv=[sys.argv[0],S+"/typo",sys.argv[2]]; sys.path.insert(0,S+"/typo"); sys.stdout.reconfigure(encoding="utf-8")
exec(open(S+"/typo/base.py",encoding="utf-8").read())
import json
ex=[("","ㄇㄟˋ ㄧㄡˇ"),("","ㄨㄛˇ ㄇㄟˋ ㄧㄡˇ"),("你有帶傘嗎？","ㄇㄟˋ ㄧㄡˇ"),("","ㄨㄛˇ ㄇㄟˋ ㄧㄡˇ ㄑㄧㄢˊ"),("我們家誰比較有錢？","ㄨㄛˇ ㄇㄟˋ ㄧㄡˇ ㄑㄧㄢˊ"),("我弟沒錢，但是","ㄨㄛˇ ㄇㄟˋ ㄧㄡˇ ㄑㄧㄢˊ"),("要不要一起去買？","ㄨㄛˇ ㄇㄟˋ ㄧㄡˇ ㄑㄧㄢˊ"),("","ㄐㄧㄣ ㄊㄧㄢ ㄇㄟˋ ㄧㄡˇ ㄕㄤˋ ㄎㄜˋ"),("","ㄨㄛˇ ㄇㄟˋ ㄇㄟ˙ ㄏㄣˇ ㄎㄜˇ ㄞˋ")]
items=[(c,r.split()) for c,r in ex]; R=random.Random(5)
for t in (D/"sents.txt").read_text(encoding="utf-8").split():
    rs=readings(t,[])
    if rs is None: continue
    items.append(("",rs)); i=R.randrange(len(rs)); nb=list(NB[rs[i]])
    if nb: items.append((R.choice(["","今天天氣很好，","昨天開會的時候他說："]),rs[:i]+[R.choice(nb)]+rs[i+1:]))
items=items[:130]; out=open(S+"/tf/data/golden.jsonl","w",encoding="utf-8")
for c,rs in items:
    c0,h=analyse(ctx_ids(c),rs)
    out.write(json.dumps({"context":c,"readings":rs,"shown":c0,"hyp":[{"mask":round(a,3),"margin":round(b,3),"index":i,"reading":q,"kind":k,"text":t} for a,b,i,q,k,t in h]},ensure_ascii=False)+"\n")
out.close(); json.dump({r:NB[r] for r in sorted(NB)},open(S+"/tf/data/similar.json","w",encoding="utf-8"),ensure_ascii=False)
print(len(items))
