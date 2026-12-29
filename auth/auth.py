"""Who may listen. nginx asks this service about every request (auth_request).

  GET  /auth/check     204 = let in, 401 = log in first, 403 = a guest may not change that
  GET  /login          the page; POST: name and password, or an invitation
  GET  /login/github   and /login/github/back: login through GitHub, for the names on the list
  POST /logout         GET /auth/me: who is logged in
  GET  /settings       features and how their change is going; POST: a wish to change them. The owner only.
                       This service cannot change anything itself: it leaves the wish in request/new.json, and
                       metrosdr-apply (root) takes from it three checked values and nothing else.

Settings: AUTH = none | local | outside (somebody in front of us checks, e.g. Cloudflare Access), GITHUB_ID, GITHUB_SECRET, PUBLIC_URL;
with AUTH=outside: OWNER, the value of the header OWNER_HEADER that marks the owner.
Data: users.json, sessions.json, invites.json in DIR, readable only by this service. Passwords and tokens are kept as hashes only.

Commands (as metrosdr-user): add NAME [--guest] | add NAME --github [--guest] | owner NAME | passwd NAME | del NAME | list | invite [HOURS]
"""
import base64
import fcntl
import getpass
import hashlib
import hmac
import html
import json
import os
import re
import secrets
import sys
import threading
import time
import urllib.parse
import urllib.request
from contextlib import contextmanager
from http.cookies import CookieError, SimpleCookie
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

DIR = os.environ.get("AUTH_DIR", "/var/lib/metrosdr/auth")
PORT = int(os.environ.get("AUTH_PORT", 9112))
MODE = os.environ.get("AUTH", "local")
GH_ID, GH_SECRET = os.environ.get("GITHUB_ID", ""), os.environ.get("GITHUB_SECRET", "")
PUBLIC = os.environ.get("PUBLIC_URL", "").rstrip("/")
OWNER, OWNER_HEADER = os.environ.get("OWNER", "").lower(), os.environ.get("OWNER_HEADER", "")
WISH = os.environ.get("WISH", "/var/lib/metrosdr/request/new.json")
SITE, STATE = os.environ.get("SITE", "/etc/metrosdr/site.json"), os.environ.get("STATE", "/etc/metrosdr/apply.json")
KEEP = 30 * 86400            # s: a login lasts
TRIES, WINDOW = 10, 600      # wrong passwords from one address in so many seconds
COOKIE = "metrosdr"

busy = threading.BoundedSemaphore(2)   # hashing takes 16 MB and a while: not twenty at once
wrong, wlock = {}, threading.Lock()


# ---------------------------------------------------------------- files (the service and the commands both write them)

def read(name):
    try:
        with open(f"{DIR}/{name}.json", encoding="utf-8") as f:
            return json.load(f)
    except FileNotFoundError:
        return {}


@contextmanager
def change(name):
    with open(f"{DIR}/{name}.lock", "a") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        d = read(name)
        yield d
        with open(f"{DIR}/{name}.tmp", "w", encoding="utf-8") as f:
            json.dump(d, f, ensure_ascii=False, indent=1)
            f.flush()
            os.fsync(f.fileno())
        os.replace(f"{DIR}/{name}.tmp", f"{DIR}/{name}.json")


digest = lambda token: hashlib.sha256(token.encode()).hexdigest()


def seal(password, salt=None):
    salt = salt or secrets.token_bytes(16)
    h = hashlib.scrypt(password.encode(), salt=salt, n=16384, r=8, p=1)
    return base64.b64encode(salt).decode() + "$" + base64.b64encode(h).decode()


NOBODY = seal(secrets.token_hex(16))


def fits(password, sealed):
    return hmac.compare_digest(seal(password, base64.b64decode(sealed.split("$")[0])), sealed)


# ---------------------------------------------------------------- sessions

def begin(user, until, guest=None):
    token = secrets.token_urlsafe(32)
    with change("sessions") as d:
        for k in [k for k, s in d.items() if s["until"] < time.time()]:
            del d[k]
        d[digest(token)] = {"user": user, "until": until} | ({"invited": True} if guest else {})
    return token


def who(token):
    """{"user", "guest"} or None. A deleted user is out at once."""
    s = read("sessions").get(digest(token)) if token else None
    if not s or s["until"] < time.time():
        return None
    if s.get("invited"):
        return {"user": s["user"], "guest": True, "owner": False}
    u = read("users").get(s["user"])
    return u and {"user": s["user"], "guest": bool(u.get("guest")), "owner": bool(u.get("owner"))}


def blocked(ip):
    with wlock:
        wrong[ip] = [t for t in wrong.get(ip, []) if t > time.time() - WINDOW]
        if not wrong[ip]:
            del wrong[ip]
            return False
        return len(wrong[ip]) >= TRIES


def missed(ip):
    with wlock:
        wrong.setdefault(ip, []).append(time.time())


PAGE = """<!doctype html><html lang="pl"><head><meta charset="utf-8"><meta name="viewport" content="width=device-width, initial-scale=1">
<meta name="theme-color" content="#12161c"><title>MetroSDR: logowanie</title><style>
body{margin:0;min-height:100vh;display:grid;place-items:center;background:#0c0f14;color:#e3e8ef;font:16px/1.4 system-ui,sans-serif}
main{width:min(320px,88vw)}h1{font-size:22px;margin:0 0 18px}label{display:block;margin:0 0 12px;color:#8b97a8;font-size:14px}
input{display:block;box-sizing:border-box;width:100%;margin-top:4px;padding:10px;font:inherit;font-size:16px;color:#e3e8ef;background:#202733;border:1px solid #262e3a;border-radius:8px}
button,.go{display:block;box-sizing:border-box;width:100%;padding:11px;margin-top:10px;border:0;border-radius:8px;background:#ffb454;color:#1c1204;font:inherit;font-weight:600;text-align:center;text-decoration:none;cursor:pointer}
.go{background:#202733;color:#e3e8ef}:focus-visible{outline:2px solid #ffb454;outline-offset:2px}p{color:#ff6b5e}
</style></head><body><main><h1>MetroSDR</h1>@@</main></body></html>"""


def github(path, token=None, data=None):
    head = {"Accept": "application/json", "User-Agent": "metrosdr"} | ({"Authorization": "Bearer " + token} if token else {})
    body = urllib.parse.urlencode(data).encode() if data else None
    with urllib.request.urlopen(urllib.request.Request(path, body, head), timeout=15) as r:
        return json.loads(r.read(100000))


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 20

    def log_message(self, *a):
        pass

    def reply(self, code, body=b"", kind="text/html; charset=utf-8", head=()):
        body = body if isinstance(body, bytes) else body.encode()
        self.send_response(code)
        for k, v in head:
            self.send_header(k, v)
        if code != 204:
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if code != 204:
            self.wfile.write(body)

    def me(self):
        if MODE == "local":
            return who(self.cookie())
        mine = MODE == "outside" and bool(OWNER and OWNER_HEADER) and self.headers.get(OWNER_HEADER, "").lower() == OWNER
        return {"user": "", "guest": False, "owner": mine}

    def settings(self, q=None):
        """The features as they are; with q, the wish to change them."""
        try:
            with open(SITE, encoding="utf-8") as f:
                now = json.load(f)["features"]
        except (OSError, ValueError, KeyError):
            return self.reply(503)
        try:
            with open(STATE, encoding="utf-8") as f:
                state = json.load(f)
            if state["s"] == "working" and time.time() - os.stat(STATE).st_mtime > 7200:
                state = {"s": "error", "text": "przerwane, spróbuj jeszcze raz"}
        except (OSError, ValueError, KeyError):
            state = {"s": "idle", "text": ""}
        if os.path.exists(WISH):
            state = {"s": "working", "text": ""}
        if q is not None:
            if state["s"] == "working":
                return self.reply(409)
            if q.get("scanner") not in ("0", "1") or q.get("speech") not in ("0", "1") or not re.fullmatch(r"[1-9][0-9]{0,2}", q.get("gb", "")):
                return self.reply(400)
            wish = {"scanner": int(q["scanner"]), "gb": int(q["gb"]), "speech": int(q["scanner"] == "1" and q["speech"] == "1")}
            os.makedirs(os.path.dirname(WISH), mode=0o700, exist_ok=True)
            with open(WISH + ".tmp", "w") as f:
                json.dump(wish, f)
            os.replace(WISH + ".tmp", WISH)
            state = {"s": "working", "text": ""}
        self.reply(200, json.dumps({**now, "state": state}, ensure_ascii=False), "application/json; charset=utf-8")

    def cookie(self, name=COOKIE):
        try:
            c = SimpleCookie(self.headers.get("Cookie", "")).get(name)
        except CookieError:
            return ""
        return c.value if c else ""

    def set_cookie(self, value, age, name=COOKIE):
        safe = "; Secure" if self.headers.get("X-Forwarded-Proto") == "https" else ""
        return "Set-Cookie", f"{name}={value}; Path=/; Max-Age={int(age)}; HttpOnly; SameSite=Lax{safe}"

    def go(self, where, *cookies):
        self.reply(303, head=[("Location", where), *cookies])

    def form(self, code=200, error="", invite=""):
        parts = [f'<p role="alert">{html.escape(error)}</p>'] if error else []
        if invite:
            parts.append(f'<form method="post" action="/login"><input type="hidden" name="invite" value="{html.escape(invite)}"><button>Wejdź jako gość</button></form>')
        else:
            parts.append('<form method="post" action="/login"><label>Nazwa<input name="user" autocomplete="username" autocapitalize="none" required autofocus></label>'
                         '<label>Hasło<input name="password" type="password" autocomplete="current-password" required></label><button>Zaloguj się</button></form>')
            if GH_ID:
                parts.append('<a class="go" href="/login/github">Zaloguj się przez GitHub</a>')
        self.reply(code, PAGE.replace("@@", "".join(parts)))

    def do_GET(self):
        url = urllib.parse.urlsplit(self.path)
        q = {k: v[0] for k, v in urllib.parse.parse_qs(url.query).items()}
        me = self.me()
        if url.path == "/auth/check":
            if not me:
                return self.reply(401)
            if me["guest"] and self.headers.get("X-Original-Method", "GET") not in ("GET", "HEAD"):
                return self.reply(403)
            return self.reply(204)
        if url.path == "/auth/me":
            return self.reply(200, json.dumps(me or {}, ensure_ascii=False), "application/json; charset=utf-8")
        if url.path == "/settings":
            return self.settings() if me and me["owner"] else self.reply(403)
        if url.path == "/login":
            return self.go("/") if me and "invite" not in q else self.form(invite=q.get("invite", ""))
        if url.path == "/login/github" and GH_ID and MODE == "local":
            state = secrets.token_urlsafe(24)
            to = urllib.parse.urlencode({"client_id": GH_ID, "redirect_uri": PUBLIC + "/login/github/back", "state": state, "allow_signup": "false"})
            return self.go("https://github.com/login/oauth/authorize?" + to, self.set_cookie(state, 600, COOKIE + "_gh"))
        if url.path == "/login/github/back" and GH_ID and MODE == "local":
            return self.github_back(q)
        self.reply(404)

    def github_back(self, q):
        state, gone = self.cookie(COOKIE + "_gh"), self.set_cookie("", 0, COOKIE + "_gh")
        if not state or not hmac.compare_digest(state.encode(), q.get("state", "").encode()) or "code" not in q:
            return self.form(400, "Logowanie przez GitHub nie powiodło się. Spróbuj jeszcze raz.")
        try:
            t = github("https://github.com/login/oauth/access_token", data={"client_id": GH_ID, "client_secret": GH_SECRET, "code": q["code"], "redirect_uri": PUBLIC + "/login/github/back"})
            name = "github:" + github("https://api.github.com/user", t["access_token"])["login"].lower()
        except (OSError, ValueError, KeyError, TypeError):
            return self.form(502, "GitHub nie odpowiedział. Spróbuj jeszcze raz.")
        if name not in read("users"):
            return self.form(403, "To konto GitHub nie ma dostępu do tego radia.")
        self.go("/", self.set_cookie(begin(name, time.time() + KEEP), KEEP), gone)

    def do_POST(self):
        self.close_connection = True
        # Only our own page may send these.
        origin = urllib.parse.urlsplit(self.headers.get("Origin", "")).netloc
        if origin not in (self.headers.get("Host"), self.headers.get("X-Forwarded-Host")) or not origin:
            return self.reply(403)
        if self.path == "/logout":
            with change("sessions") as d:
                d.pop(digest(self.cookie()), None)
            return self.go("/login", self.set_cookie("", 0))
        me = self.me() if self.path == "/settings" else None
        if self.path == "/settings" and not (me and me["owner"]):
            return self.reply(403)
        if self.path != "/settings" and (self.path != "/login" or MODE != "local"):
            return self.reply(404)
        try:
            n = int(self.headers.get("Content-Length", ""))
            if not 0 < n <= 4000:
                raise ValueError
            q = {k: v[0] for k, v in urllib.parse.parse_qs(self.rfile.read(n).decode()).items()}
        except ValueError:
            return self.reply(400)
        if self.path == "/settings":
            return self.settings(q)
        ip = self.headers.get("X-Real-IP", "")
        if blocked(ip):
            return self.form(429, "Za dużo nieudanych prób. Poczekaj 10 minut.")
        if "invite" in q:
            i = read("invites").get(digest(q["invite"]))
            if not i or i["until"] < time.time():
                missed(ip)
                return self.form(403, "To zaproszenie już nie działa. Poproś o nowe.")
            return self.go("/", self.set_cookie(begin("gość", i["until"], guest=True), i["until"] - time.time()))
        name = q.get("user", "").strip().lower()
        u = read("users").get(name, {})
        with busy:   # the same work for an unknown name, so that the time does not give it away
            good = fits(q.get("password", ""), u.get("password") or NOBODY)
        if not (good and u.get("password")):
            missed(ip)
            return self.form(401, "Nazwa lub hasło się nie zgadza.")
        self.go("/", self.set_cookie(begin(name, time.time() + KEEP), KEEP))


# ---------------------------------------------------------------- commands

def ask_password():
    if not sys.stdin.isatty():
        p = again = sys.stdin.readline().rstrip("\n")
    else:
        p, again = getpass.getpass("Hasło (co najmniej 10 znaków): "), getpass.getpass("Jeszcze raz: ")
    if p != again:
        sys.exit("Hasła są różne. Nic nie zmieniono.")
    if len(p) < 10:
        sys.exit("Hasło musi mieć co najmniej 10 znaków. Nic nie zmieniono.")
    return seal(p)


def end_sessions(name):
    with change("sessions") as d:
        for k in [k for k, s in d.items() if s["user"] == name and not s.get("invited")]:
            del d[k]


def command(a):
    flags, rest = {x for x in a if x.startswith("--")}, [x for x in a if not x.startswith("--")]
    what, name = rest[0] if rest else "", rest[1].lower() if len(rest) > 1 else ""
    if flags - {"--guest", "--github"}:
        sys.exit("Nieznana opcja: " + " ".join(flags - {"--guest", "--github"}))
    if what in ("add", "passwd", "del", "owner"):
        if "--github" in flags:
            name = "github:" + name
        if not re.fullmatch(r"(github:)?[\w.@-]{1,60}", name):
            sys.exit("Podaj nazwę: litery, cyfry, kropka, myślnik.")
        users = read("users")
        if (name in users) == (what == "add"):
            sys.exit(f"Konto {name} już istnieje." if what == "add" else f"Nie ma konta {name}.")
        if what == "passwd" and name.startswith("github:"):
            sys.exit("To konto loguje się przez GitHub i nie ma tu hasła.")
        if what == "owner" and users[name].get("guest"):
            sys.exit("Gość nie może być właścicielem.")
        password = None if what in ("del", "owner") or name.startswith("github:") else ask_password()
        with change("users") as d:
            if what == "del":
                del d[name]
            elif what == "add":
                # The first full account is the one that may switch features on the page.
                d[name] = {"password": password, "guest": "--guest" in flags, "owner": "--guest" not in flags and not any(u.get("owner") for u in d.values())}
            elif what == "owner":
                d[name]["owner"] = True
            else:
                d[name]["password"] = password
        if what not in ("add", "owner"):
            end_sessions(name)
        print({"add": "Dodano konto", "del": "Usunięto konto", "passwd": "Zmieniono hasło konta", "owner": "Funkcje na stronie może teraz zmieniać"}[what], name)
    elif what == "list":
        for n, u in sorted(read("users").items()):
            print(n + (" (gość)" if u.get("guest") else " (właściciel)" if u.get("owner") else ""))
    elif what == "invite":
        try:
            hours = float(name or 24)
        except ValueError:
            hours = 0
        if not 0 < hours <= 24 * 30:
            sys.exit("Podaj liczbę godzin od 1 do 720.")
        token = secrets.token_urlsafe(24)
        with change("invites") as d:
            for k in [k for k, i in d.items() if i["until"] < time.time()]:
                del d[k]
            d[digest(token)] = {"until": time.time() + hours * 3600}
        print(f"Zaproszenie dla gościa, ważne {hours:g} h:\n{PUBLIC or 'https://ADRES-RADIA'}/login?invite={token}")
    else:
        sys.exit("""Użycie: metrosdr-user add NAZWA [--guest]            nowe konto (gość nie zmienia mapy ani nagrań)
        metrosdr-user add NAZWA --github [--guest]  wpuść konto z GitHuba
        metrosdr-user owner NAZWA                   pozwól zmieniać funkcje na stronie (pierwsze konto może od razu)
        metrosdr-user passwd NAZWA | del NAZWA | list
        metrosdr-user invite [GODZINY]              link dla gościa, domyślnie na 24 godziny""")


if __name__ == "__main__":
    os.umask(0o077)
    os.makedirs(DIR, mode=0o700, exist_ok=True)
    if len(sys.argv) > 1 and sys.argv[1] == "serve":
        ThreadingHTTPServer.request_queue_size = 64   # by default only 5 may wait, more are thrown out
        ThreadingHTTPServer(("127.0.0.1", PORT), Handler).serve_forever()
    else:
        command(sys.argv[1:])
