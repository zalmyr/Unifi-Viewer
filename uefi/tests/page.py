"""Use the settings page from tests: page.py PORT IMG path [json | @file]     (PORT: the forwarded 443; IMG: the stick image, for the PIN)
Chooses the password "test-password" if none is set, signs in, and keeps the session in IMG.session. path "status" reads the status."""
import json, os, ssl, subprocess, sys, urllib.error, urllib.request

PW = "test-password"
ctx = ssl.create_default_context(); ctx.check_hostname = False; ctx.verify_mode = ssl.CERT_NONE


def call(port, path, body=None, session=""):
    r = urllib.request.Request(f"https://127.0.0.1:{port}/api/{path}", data=body, headers={"X-Session": session})
    try:
        with urllib.request.urlopen(r, context=ctx, timeout=120) as f: return f.status, f.read()
    except urllib.error.HTTPError as e: return e.code, e.read()


def page(port, img, path, body=None):
    keep = img + ".session"; sid = open(keep).read() if os.path.exists(keep) else ""
    code, out = call(port, path, body, sid)
    if code == 401:
        if json.loads(call(port, "state")[1])["setup"]:
            st = subprocess.run(["mtype", "-i", img, "::/UVIEW/state/state.json"], env={**os.environ, "MTOOLS_SKIP_CHECK": "1"}, capture_output=True, text=True).stdout
            j = json.loads(call(port, "setup", json.dumps({"pin": json.loads(st)["pin"], "new": PW}).encode())[1])
        else: j = json.loads(call(port, "login", json.dumps({"password": PW}).encode())[1])
        if not j["ok"]: sys.exit(f"could not sign in: {j}")
        open(keep, "w").write(j["session"]); code, out = call(port, path, body, j["session"])
    return out.decode()


if __name__ == "__main__":
    a = sys.argv[4] if len(sys.argv) > 4 else "{}"
    print(page(sys.argv[1], sys.argv[2], sys.argv[3], None if sys.argv[3] == "status" else open(a[1:], "rb").read() if a[0] == "@" else a.encode()))
