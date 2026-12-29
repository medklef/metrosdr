"""python3 test_auth.py: logging in, guests, invitations, and everything that must be refused."""
import http.client, json, os, stat, subprocess, sys, tempfile, time, urllib.parse
H = os.path.dirname(os.path.abspath(__file__)); D = tempfile.mkdtemp() + "/auth"; P = 9129; bad = 0
ENV = {**os.environ, "AUTH_DIR": D, "AUTH_PORT": str(P), "AUTH": "local", "PUBLIC_URL": "https://r.example", "GITHUB_ID": "abc", "GITHUB_SECRET": "x", "WISH": D + "/r/new.json", "SITE": D + "/site.json", "STATE": D + "/apply.json"}
def ok(n, c):
    global bad; bad += not c; print("OK  " if c else "BLAD", n)
def cmd(*a, pw=""): return subprocess.run([sys.executable, H + "/auth.py", *a], env=ENV, input=pw + "\n", capture_output=True, text=True)
def go(method, path, body=None, cookie="", origin="http://r", ip="1.1.1.1", **head):
    c = http.client.HTTPConnection("127.0.0.1", P, timeout=10); h = {"Host": "r", "X-Real-IP": ip, "Cookie": cookie, **{k.replace("_", "-"): v for k, v in head.items()}}
    if origin and method == "POST": h["Origin"] = origin
    if body is not None: body = urllib.parse.urlencode(body); h["Content-Type"] = "application/x-www-form-urlencoded"
    c.request(method, path, body, h); r = c.getresponse(); t = r.read().decode()
    return r.status, t, r.headers.get_all("Set-Cookie") or [], r.headers.get("Location")
jar = lambda r: r[2][0].split(";")[0] if r[2] else ""
login = lambda u, p, **k: go("POST", "/login", {"user": u, "password": p}, **k)
G, B = "bardzo-dobre-haslo", "nie-to-haslo-wcale"
ok("dodanie konta", cmd("add", "Ala", pw=G).returncode == 0); ok("krotkie haslo odrzucone", cmd("add", "ola", pw="abc").returncode != 0)
ok("drugie takie samo odrzucone", cmd("add", "ala", pw=G).returncode != 0); ok("zla nazwa odrzucona", cmd("add", "a/../b", pw=G).returncode != 0)
cmd("add", "ewa", "--guest", pw=G); cmd("add", "Kot", "--github")
raw = open(D + "/users.json").read(); ok("hasla nie widac w pliku", G not in raw); ok("plik tylko dla uslugi", stat.S_IMODE(os.stat(D + "/users.json").st_mode) == 0o600)
srv = subprocess.Popen([sys.executable, H + "/auth.py", "serve"], env=ENV)
try:
    for _ in range(50):
        try: go("GET", "/login"); break
        except OSError: time.sleep(.1)
    ok("bez logowania 401", go("GET", "/auth/check")[0] == 401); ok("zmyslone ciasteczko 401", go("GET", "/auth/check", cookie="metrosdr=abc")[0] == 401)
    ok("zle haslo", login("ala", B)[0] == 401); ok("nieznana nazwa", login("nikt", B)[0] == 401); ok("konto z GitHuba bez hasla", login("github:kot", "")[0] == 401)
    r = login("ala", G, X_Forwarded_Proto="https"); c = jar(r); ok("logowanie", r[0] == 303 and r[3] == "/"); ok("ciasteczko chronione", all(x in r[2][0] for x in ("HttpOnly", "SameSite=Lax", "Secure")))
    ok("wpuszcza", go("GET", "/auth/check", cookie=c)[0] == 204); ok("wlasciciel moze zmieniac", go("GET", "/auth/check", cookie=c, X_Original_Method="POST")[0] == 204)
    ok("kto to", json.loads(go("GET", "/auth/me", cookie=c)[1]) == {"user": "ala", "guest": False, "owner": True})
    g = jar(login("ewa", G)); ok("gosc slucha", go("GET", "/auth/check", cookie=g)[0] == 204); ok("gosc nie zmienia", go("GET", "/auth/check", cookie=g, X_Original_Method="POST")[0] == 403)
    ok("obca strona odrzucona", login("ala", G, origin="http://zla")[0] == 403 and login("ala", G, origin="")[0] == 403)
    json.dump({"features": {"scanner": 1, "gb": 2, "speech": 0}}, open(D + "/site.json", "w")); W = {"scanner": "0", "gb": "5", "speech": "1"}; J = lambda r: json.loads(r[1])
    cmd("add", "jan", pw=G); j = jar(login("jan", G)); ok("funkcje tylko dla wlasciciela", [go("GET", "/settings", cookie=x)[0] for x in (g, j, "", c)] == [403, 403, 403, 200] and [go("POST", "/settings", W, cookie=x)[0] for x in (g, j, "")] == [403] * 3)
    ok("funkcje: obca strona odrzucona", go("POST", "/settings", W, cookie=c, origin="http://zla")[0] == 403)
    ok("funkcje: zle wartosci", all(go("POST", "/settings", {**W, k: v}, cookie=c)[0] == 400 for k, v in (("scanner", "2"), ("gb", "0"), ("gb", "1;id"), ("gb", "1000"), ("gb", "\u0661"), ("speech", "tak"))) and not os.path.exists(D + "/r/new.json"))
    r = go("POST", "/settings", W, cookie=c); ok("funkcje: zyczenie zapisane", r[0] == 200 and J(r)["state"]["s"] == "working" and json.load(open(D + "/r/new.json")) == {"scanner": 0, "gb": 5, "speech": 0}); ok("funkcje: drugie naraz odrzucone", go("POST", "/settings", W, cookie=c)[0] == 409)
    os.remove(D + "/r/new.json"); json.dump({"s": "error", "text": "brak miejsca"}, open(D + "/apply.json", "w")); ok("funkcje: widac blad", J(go("GET", "/settings", cookie=c))["state"]["text"] == "brak miejsca")
    cmd("owner", "jan"); ok("drugi wlasciciel", go("GET", "/settings", cookie=j)[0] == 200); ok("gosc nie bedzie wlascicielem", cmd("owner", "ewa").returncode != 0)
    link = cmd("invite", "1").stdout.split()[-1]; tok = link.split("invite=")[1]; ok("link zaproszenia", link.startswith("https://r.example/login?invite="))
    ok("strona zaproszenia", "Wejdź jako gość" in go("GET", "/login?invite=" + tok)[1]); r = go("POST", "/login", {"invite": tok}); i = jar(r)
    ok("zaproszenie wpuszcza goscia", r[0] == 303 and go("GET", "/auth/check", cookie=i)[0] == 204 and go("GET", "/auth/check", cookie=i, X_Original_Method="POST")[0] == 403)
    d = json.load(open(D + "/invites.json")); [v.update(until=1) for v in d.values()]; json.dump(d, open(D + "/invites.json", "w")); ok("wygasle zaproszenie", go("POST", "/login", {"invite": tok}, ip="3.3.3.3")[0] == 403)
    ok("nic nie wstrzykuje", "<script>" not in go("GET", "/login?invite=" + urllib.parse.quote('"><script>'))[1])
    r = go("GET", "/login/github"); ok("GitHub: przekierowanie", r[3].startswith("https://github.com/login/oauth/authorize?") and "state=" in r[3])
    ok("GitHub: zly stan odrzucony", go("GET", "/login/github/back?code=1&state=zly", cookie=jar(r))[0] == 400 and go("GET", "/login/github/back?code=1&state=")[0] == 400)
    ok("wylogowanie", go("POST", "/logout", {}, cookie=c)[0] == 303 and go("GET", "/auth/check", cookie=c)[0] == 401)
    c = jar(login("ala", G)); cmd("passwd", "ala", pw=B); ok("zmiana hasla wylogowuje", go("GET", "/auth/check", cookie=c)[0] == 401 and login("ala", B)[0] == 303)
    c = jar(login("ala", B)); cmd("del", "ala"); ok("usuniete konto traci dostep", go("GET", "/auth/check", cookie=c)[0] == 401)
    s = [login("ewa", B, ip="9.9.9.9")[0] for _ in range(12)]; ok("blokada po 10 probach", s[:10] == [401] * 10 and s[10:] == [429] * 2 and login("ewa", G, ip="8.8.8.8")[0] == 303)
finally: srv.kill()
srv = subprocess.Popen([sys.executable, H + "/auth.py", "serve"], env={**ENV, "AUTH": "none", "AUTH_PORT": str(P)})
try:
    time.sleep(.7); ok("bez logowania: wpuszcza", go("GET", "/auth/check")[0] == 204); ok("bez logowania: funkcje zamkniete", go("GET", "/settings")[0] == 403)
finally: srv.kill()
srv = subprocess.Popen([sys.executable, H + "/auth.py", "serve"], env={**ENV, "AUTH": "outside", "OWNER": "Ja@x.pl", "OWNER_HEADER": "X-Kto"})
try:
    time.sleep(.7); ok("logowanie przed radiem: wlasciciel po naglowku", [go("GET", "/settings", X_Kto=k)[0] for k in ("ja@x.pl", "inny@x.pl", "")] == [200, 403, 403])
finally: srv.kill()
sys.exit(bool(bad))
