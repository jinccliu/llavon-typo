# Checks FILE.tsv against the IME's own reading table. Lists every character
# that has several readings so the author can check the one that was chosen.
import sys, json, pathlib
sys.stdout.reconfigure(encoding="utf-8")
here = pathlib.Path(__file__).resolve().parent
table = json.loads((here / "../../ime_typo/ime-core/table/bopomofo_char.json").read_text(encoding="utf-8"))
chars = {}
for reading, values in table.items():
    for ch in values: chars.setdefault(ch, set()).add(reading.rstrip(" "))
bad = 0; seen = set(); poly = {}
lines = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8").splitlines()
for number, line in enumerate(lines, 1):
    parts = line.split("\t")
    if len(parts) != 4: print(f"line {number}: {len(parts)} columns"); bad += 1; continue
    domain, context, text, readings = parts; rs = readings.split(" ")
    if not 2 <= len(text) <= 40 or len(rs) != len(text): print(f"line {number}: {len(text)} characters, {len(rs)} readings: {text}"); bad += 1; continue
    if text in seen: print(f"line {number}: duplicate {text}"); bad += 1
    seen.add(text)
    for ch, r in zip(text, rs):
        if r == "=":
            if ch in chars and ch >= "\u4e00": print(f"line {number}: {ch} needs a reading"); bad += 1
        elif r not in chars.get(ch, ()): print(f"line {number}: {ch} is not {r}; table has {sorted(chars.get(ch, ()))}"); bad += 1
        elif len(chars[ch]) > 1: poly.setdefault((ch, r), []).append(number)
print(f"{len(lines)} lines, {bad} problems")
if "--poly" in sys.argv:
    for (ch, r), where in sorted(poly.items()): print(ch, r, "of", "/".join(sorted(chars[ch])), "lines", where[:8])
