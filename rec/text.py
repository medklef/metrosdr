"""Writes down what was said in the recordings, one at a time, with Whisper on this computer. Nothing leaves it.
text.py [recordings] [whisper-cli] [model]  ->  texts.json {recording id: text}; "" = nothing readable in it.
rec.py joins the texts to its list."""
import ctypes, json, os, re, subprocess, sys, tempfile, time, wave

arg = lambda n, d: sys.argv[n] if len(sys.argv) > n else d
DIR, CLI, MODEL = arg(1, "/var/lib/metrosdr/rec"), arg(2, "/opt/metrosdr/whisper-cli"), arg(3, "/opt/metrosdr/whisper/ggml-large-v3-turbo-q5_0.bin")
THREADS = os.environ.get("THREADS", "3")
SHORTEST, LONGEST = 3, 120   # s: a shorter one holds no sentence; of a longer one only the beginning is read

SITE = os.environ.get("SITE", "/etc/metrosdr/site.json")
AIR = "Radio call, air traffic control. Ryanair, Wizz Air, LOT, approach, runway, flight level, cleared, descend, QNH, squawk."


def hint(i):
    """Language and the words to expect: without them it misspells every local name.
    site.json: "speech": {"language": "pl", "groups": {"group on the map": {"language": "pl", "words": "..."}}}"""
    try:
        with open(SITE, encoding="utf-8") as f:
            s = json.load(f).get("speech", {})
    except (OSError, ValueError):
        s = {}
    lang, g = s.get("language", "pl"), s.get("groups", {}).get(i["group"])
    if g:
        return g.get("language", lang), g.get("words", "")
    if i["mode"] == "AM" and 118e6 <= i["f"] < 137e6:
        return "en", AIR
    return lang, ""


# What Whisper writes when it hears only noise: remains of the film subtitles it was taught on.
NOISE = re.compile(r"(dzi[eę]kuj[eę] za (ogl[aą]danie|uwag[eę]|wysłuchanie)|wszystkie prawa zastrzeżone|napisy (stworzone|wykonał|by)[^.]*|zdjęcia i montaż|thank you for watching|thanks for watching|subtitles by[^.]*)[.! ]*", re.I)
words = lambda s: re.findall(r"\w+", s.lower())


def tidy(text, prompt=""):
    text = re.sub(r"\[[^\]]*\]|\*[^*]*\*|\([^)]*\)|♪", " ", text)
    text = " ".join(NOISE.sub(" ", text).split())
    # The same word or phrase over and over: once is enough.
    text = re.sub(r"\b((?!\d)\w[^.!?]{0,60}?)(?:[\s,.!?…-]+\1\b){2,}", r"\1", text, flags=re.I)
    text = re.sub(r"(?:^|(?<=\s))-\s+|^[\s.,!?…-]+|(?:\s*\.{2,}|…)+$", "", text).strip()
    w = words(text)
    if len(set(w)) < 3:
        return ""
    if prompt:                            # it repeats the hint back when it hears nothing
        known, pairs = words(prompt), list(zip(w, w[1:]))
        if len(w) > 3 and sum(p in set(zip(known, known[1:])) for p in pairs) > 0.6 * len(pairs):
            return ""
    return text[:3000]


def packets(b):
    """The Opus packets of an Ogg file."""
    p, cur, out = 0, b"", []
    while p + 27 <= len(b):
        n = b[p + 26]
        q = p + 27 + n
        for size in b[p + 27:q]:
            cur += b[q:q + size]
            q += size
            if size < 255:
                out.append(cur)
                cur = b""
        p = q
    return out[2:]


def to_wav(src, dst):
    opus = ctypes.CDLL("libopus.so.0")
    opus.opus_decoder_create.restype = ctypes.c_void_p
    opus.opus_decoder_create.argtypes = [ctypes.c_int32, ctypes.c_int, ctypes.c_void_p]
    opus.opus_decode.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_int32, ctypes.c_void_p, ctypes.c_int, ctypes.c_int]
    opus.opus_decoder_destroy.argtypes = [ctypes.c_void_p]
    dec, pcm = opus.opus_decoder_create(16000, 1, None), (ctypes.c_int16 * 1920)()
    with open(src, "rb") as f, wave.open(dst, "wb") as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(16000)
        for p in packets(f.read())[:LONGEST * 50]:
            n = opus.opus_decode(dec, p, len(p), pcm, 1920, 0)
            if n > 0:
                w.writeframes(bytes(pcm)[:2 * n])
    opus.opus_decoder_destroy(dec)


def read(i):
    lang, prompt = hint(i)
    with tempfile.TemporaryDirectory() as d:
        to_wav(f"{DIR}/{i['id']}.opus", d + "/a.wav")
        text = ""
        # It always works through 30 s. For a short recording 20 s will do and saves a third of the time;
        # now and then that gives nothing, then once more in full.
        for window in ("1000", "0") if i["secs"] <= 16 else ("0",):
            r = subprocess.run([CLI, "-m", MODEL, "-t", THREADS, "-l", lang, "-nt", "-np", "-ac", window, "-f", d + "/a.wav"] + (["--prompt", prompt] if prompt else []),
                               capture_output=True, text=True, errors="replace", timeout=3600)
            if r.returncode:
                raise RuntimeError(r.stderr[-300:])
            text = tidy(r.stdout, prompt)
            if text:
                break
    return text


def load(name, empty):
    try:
        with open(f"{DIR}/{name}", encoding="utf-8") as f:
            return json.load(f)
    except (OSError, ValueError):
        return empty


def store(texts):
    with open(DIR + "/texts.tmp", "w", encoding="utf-8") as f:
        json.dump(texts, f, ensure_ascii=False)
        f.flush()
        os.fsync(f.fileno())
    os.replace(DIR + "/texts.tmp", DIR + "/texts.json")


def main():
    failed = set()
    while True:
        items, texts = load("index.json", {}).get("items", []), load("texts.json", {})
        todo = [i for i in items if i["kind"] == "mowa" and i["group"] != "Nastawione" and i["secs"] >= SHORTEST and i["id"] not in texts and i["id"] not in failed]
        if not todo:
            time.sleep(30)
            continue
        i, t = max(todo, key=lambda i: i["t"]), time.time()   # the newest first
        try:
            text = read(i)
        except Exception as e:      # deleted meanwhile, or the program broke: the next one may be fine
            print(i["id"], repr(e), flush=True)
            failed.add(i["id"])
            time.sleep(10)
            continue
        ids = {k["id"] for k in load("index.json", {}).get("items", [])}
        texts[i["id"]] = text
        store({k: v for k, v in texts.items() if k in ids} if ids else texts)
        print(f"{i['id']}: {i['secs']:.0f} s of sound, {time.time() - t:.0f} s of work, {len(words(text))} words, {len(todo) - 1} left", flush=True)


if __name__ == "__main__":
    main()
