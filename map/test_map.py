import json, os, subprocess, sys, tempfile, threading, time, urllib.error, urllib.request
d = tempfile.mkdtemp(); F = d + "/m.json"; P = 9119; H = os.path.dirname(os.path.abspath(__file__))
srv = subprocess.Popen([sys.executable, H + "/map.py", F, str(P)]); bad = 0
def go(path="/map", body=None, kind="application/json"):
    r = urllib.request.Request(f"http://127.0.0.1:{P}{path}", None if body is None else (body if isinstance(body, bytes) else json.dumps(body).encode()), {"Content-Type": kind} if body is not None else {})
    try:
        with urllib.request.urlopen(r, timeout=5) as x: return x.status, x.read()
    except urllib.error.HTTPError as e: return e.code, e.read()
def ok(n, c):
    global bad; bad += not c; print("OK  " if c else "BLAD", n)
try:
    for _ in range(50):
        try: go(); break
        except OSError: time.sleep(.1)
    I = dict(f=150200000, name="R9 żółć", group="Kolej", note="a;b\n\"c\"", mode="NFM", bw=12500, step=25000, heard="2026-12-28")
    s, b = go(body={"op": "put", "item": I}); i = json.loads(b)["items"][0]; ok("dodanie", s == 200 and i["name"] == "R9 żółć" and i["id"])
    s, b = go(body={"op": "put", "item": dict(i, name="=1+1")}); ok("edycja bez duplikatu", len(json.loads(b)["items"]) == 1)
    s, b = go("/map.csv"); t = b.decode("utf-8-sig"); ok("csv", "150,200000;'=1+1;Kolej" in t and t.count("\n") == 2)
    ok("json", json.loads(go("/map.json")[1])[0]["f"] == 150200000)
    for n, q in {"bez nazwy": dict(I, name=" "), "nan": dict(I, f="x"), "poza": dict(I, f=1), "tryb": dict(I, mode="<b>"), "id": dict(I, id="../x"), "data": dict(I, heard="wczoraj"), "nic": None}.items():
        ok("odrzuca: " + n, go(body={"op": "put", "item": q})[0] == 400)
    ok("odrzuca: nie-JSON", go(body=b"{", )[0] == 400 and go(body=b"[]")[0] == 400); ok("odrzuca: formularz", go(body=b"a=1", kind="text/plain")[0] == 415)
    ok("odrzuca: za duze", go(body=b" " * 30000)[0] == 400); ok("inne sciezki", go("/../etc/passwd")[0] == 404)
    T = [threading.Thread(target=go, kwargs={"body": {"op": "put", "item": dict(I, f=151000000 + k)}}) for k in range(30)]; [t.start() for t in T]; [t.join() for t in T]
    ok("rownoczesne zapisy", len(json.loads(go()[1])["items"]) == 31)
    go(body={"op": "del", "id": i["id"]}); ok("usuwanie", len(json.loads(go()[1])["items"]) == 30); ok("kopia", len(json.load(open(F + ".bak"))["items"]) == 31)
    n = json.loads(go()[1])["items"]; k = n[0]
    s, b = go(body={"op": "import", "items": n + [dict(I, name="Nowy", id=k["id"])]}); d = json.loads(b)["items"]
    ok("wczytanie cudzej mapy", len(d) == len(n) + 1 and len({i["id"] for i in d}) == len(d)); ok("cudza data nie przechodzi", next(i for i in d if i["name"] == "Nowy")["heard"] == "")
    ok("zly plik nic nie zmienia", go(body={"op": "import", "items": [dict(I, name="X"), {"f": 1}]})[0] == 400 and len(json.loads(go()[1])["items"]) == len(d)); ok("odrzuca: import nie-lista", go(body={"op": "import", "items": 5})[0] == 400)
finally: srv.kill()
sys.exit(bool(bad))
