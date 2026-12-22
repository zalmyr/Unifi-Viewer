#!/usr/bin/env python3
"""Downloads Alpine packages and checks them the way apk does: index signature -> package checksum -> data hash.
usage: apk.py KEYDIR CACHE OUTDIR MIRROR package...   (OUTDIR gets one folder per package, and versions.txt)"""
import base64, hashlib, io, os, subprocess, sys, tarfile, tempfile, zlib

keys, cache, out, mirror, want = sys.argv[1], sys.argv[2], sys.argv[3], sys.argv[4], sys.argv[5:]
os.makedirs(cache, exist_ok=True)

def get(url, path):
    if not os.path.exists(path):
        subprocess.run(["curl", "-fsSL", "--retry", "3", "-o", path + ".part", url], check=True)
        os.rename(path + ".part", path)
    return open(path, "rb").read()

def streams(b):
    """the gzip members of a package: signature, control, data; as (raw, unpacked)"""
    r = []
    while b:
        z = zlib.decompressobj(31)
        u = z.decompress(b) + z.flush()
        r.append((b[:len(b) - len(z.unused_data)], u))
        b = z.unused_data
    return r

def signed(sig, body):
    with tarfile.open(fileobj=io.BytesIO(sig)) as t:
        m = t.getmembers()[0]
        s = t.extractfile(m).read()
    kind, key = m.name.split(".", 3)[2], os.path.basename(m.name.split(".", 3)[3])
    with tempfile.NamedTemporaryFile() as f:
        f.write(s); f.flush()
        alg = {"RSA": "-sha1", "RSA256": "-sha256"}[kind]
        subprocess.run(["openssl", "dgst", alg, "-verify", os.path.join(keys, key), "-signature", f.name], input=body, check=True, stdout=subprocess.DEVNULL)

idx = {}
for repo in ("main", "community"):
    p = os.path.join(cache, f"APKINDEX.{repo}.tar.gz")
    s = streams(get(f"{mirror}/{repo}/x86_64/APKINDEX.tar.gz", p))
    signed(s[0][1], b"".join(x[0] for x in s[1:]))
    with tarfile.open(fileobj=io.BytesIO(b"".join(x[1] for x in s[1:]))) as t:
        text = t.extractfile("APKINDEX").read().decode()
    for b in text.split("\n\n"):
        d = dict(l.split(":", 1) for l in b.splitlines() if ":" in l)
        if "P" in d: idx[d["P"]] = (repo, d["V"], d["C"])

os.makedirs(out, exist_ok=True)
with open(os.path.join(out, "versions.txt"), "w") as v:
    for p in want:
        repo, ver, c = idx[p]
        s = streams(get(f"{mirror}/{repo}/x86_64/{p}-{ver}.apk", os.path.join(cache, f"{p}-{ver}.apk")))
        ctl = s[-2]
        assert c[:2] == "Q1" and base64.b64decode(c[2:]) == hashlib.sha1(ctl[0]).digest(), f"{p}: wrong checksum"
        with tarfile.open(fileobj=io.BytesIO(ctl[1])) as t:
            info = t.extractfile(".PKGINFO").read().decode()
        h = [l.split("=")[1].strip() for l in info.splitlines() if l.startswith("datahash")][0]
        assert h == hashlib.sha256(s[-1][0]).hexdigest(), f"{p}: wrong data hash"
        d = os.path.join(out, p)
        os.makedirs(d, exist_ok=True)
        with tarfile.open(fileobj=io.BytesIO(s[-1][1])) as t: t.extractall(d, filter="tar")
        v.write(f"{p} {ver}\n")
