"""What changed between two decompiled Viewport apps: compare.py OLD NEW
The app's names are shortened differently in every build (C1979d becomes C2051d), so names are flattened first,
classes that are then identical are dropped, and the rest are paired by what is left."""
import collections, difflib, glob, os, re, sys

# classes that decide how the Viewport talks to Protect
WIRE = [("Control channel (7442)", "x-version"), ("Adoption", "AdoptHandler"), ("Set inform", "InformHandler"), ("Local API (8080)", "/api/info"), ("Local server", "HttpDaemon"),
        ("Sign-in", "passwordNew"), ("Discovery (10001)", "DiscoveryDaemon"), ("Discovery reply", "ResponsePacket"), ("Discovery reply contents", "1385fe74-06ad-496f-933e-c1785e3d7947"),
        ("Stream address", "StreamUrlRepository"), ("Stream connection", "playerId"), ("UCP4 messages", "ucp4"), ("Device information", "sw_version"), ("TLS trust", "nvr_fingerprint")]
SHORT = re.compile(r"[fF]\d{3,6}\w*|[a-zA-Z]*[cC]\d{3,5}\w*|[a-zA-Z]{1,2}\d{0,3}|[a-z]{1,3}Var\d*")


def norm(t):
    t = re.sub(r"/\*.*?\*/", "", t, flags=re.S)
    t = re.sub(r"^\s*(import|package|@DebugMetadata|@Metadata|//).*$", "", t, flags=re.M)
    out = []
    for k in re.findall(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'|\w+|[^\s\w]', t):
        if k[0] == '"' and ("Method not" in k or re.match(r'"\(.*\)', k)): k = '"~"'
        elif SHORT.fullmatch(k): k = "x"
        out.append(k)
    return re.sub(r"\s*([;{}])\s*", r"\1\n", re.sub(r"x( \. x)+", "x", " ".join(out)))


def load(root):
    d = {}
    for f in glob.glob(root + "/**/*.java", recursive=True):
        t = open(f, errors="replace").read(); d[os.path.relpath(f, root)[:-5]] = (norm(t), t)
    if not d: sys.exit(f"nothing decompiled in {root}")
    return d


def strings(d):
    s = {k[1:-1] for v in d.values() for k in re.findall(r'"(?:[^"\\\n]|\\.)*"|\'(?:[^\'\\\n]|\\.)*\'', re.sub(r"/\*.*?\*/", "", v[1], flags=re.S)) if k[0] == '"'}
    return {x for x in s if 3 < len(x) < 90 and not re.search(r"Method not|\\u00|^[(L].*;|^\w{1,3}[.$]", x)}


a, b = load(sys.argv[1]), load(sys.argv[2])
ca, cb = (collections.Counter(v[0] for v in d.values()) for d in (a, b))
ra = {k: v for k, v in a.items() if ca[v[0]] > cb[v[0]]}; rb = {k: v for k, v in b.items() if cb[v[0]] > ca[v[0]]}
print(f"{len(a)} classes before, {len(b)} now; {len(ra)} and {len(rb)} are not the same after flattening names\n")
changed = 0
for what, mark in WIRE:
    olds, news = ([k for k, v in d.items() if mark in v[1]] for d in (a, b))
    if not olds or not news: print(f"## {what}: LOOK HERE, \"{mark}\" is in {len(olds)} classes before and {len(news)} now\n"); changed += 1; continue
    olds, news = [k for k in olds if k in ra], [k for k in news if k in rb]
    diff = []
    for n in news:
        best = max(olds, key=lambda o: difflib.SequenceMatcher(None, a[o][0].split("\n"), b[n][0].split("\n"), autojunk=False).ratio(), default=None)
        if best: olds.remove(best)
        d = [l for l in difflib.unified_diff((a[best][0] if best else "").split("\n"), b[n][0].split("\n"), n=0, lineterm="") if not l.startswith(("---", "+++", "@@"))]
        moved = collections.Counter(l[1:] for l in d if l[0] == "-") & collections.Counter(l[1:] for l in d if l[0] == "+")   # only moved within the class
        d = [l for l in d if l[1:] not in moved and l[1:].strip(" ;{}")]
        if d: diff += [f"{best or '(new)'} -> {n}"] + ["  " + l[:220] for l in d[:60]] + ([f"  ... {len(d) - 60} more"] if len(d) > 60 else [])
    diff += [f"{o} -> (gone)" for o in olds]
    if diff: changed += 1
    print(f"## {what}: " + ("same\n" if not diff else "CHANGED\n" + "\n".join(diff) + "\n"))
sa, sb = strings(a), strings(b)
for t, s in (("New texts", sb - sa), ("Removed texts", sa - sb)): print(f"## {t} ({len(s)})\n" + "\n".join("  " + x for x in sorted(s)) + "\n")
print(f"RESULT: {changed} of {len(WIRE)} parts that talk to Protect differ")
