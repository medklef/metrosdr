"use strict";
const VERSION = new URL(document.currentScript.src).search;  // ?v=… added by install.sh
const $ = (id) => document.getElementById(id);
const clamp = (v, a, b) => Math.max(a, Math.min(b, v));
const FMIN = 500e3, FMAX = 1766e6;
const MODES = {  // [filter min, max, default, step, tuning step]
  WFM: [50000, 230000, 200000, 5000, 100000], NFM: [5000, 40000, 12500, 500, 12500], AM: [2000, 14000, 8000, 500, 5000],
  USB: [500, 6000, 2700, 100, 100], LSB: [500, 6000, 2700, 100, 100], CW: [100, 2000, 500, 50, 10], DSB: [2000, 14000, 6000, 500, 1000],
};
const STEPS = [1, 10, 50, 100, 500, 1000, 5000, 6250, 8333, 9000, 10000, 12500, 25000, 50000, 100000, 1000000];

// ------------------------------------------------------------------ state

const saved = (() => { try { return JSON.parse(localStorage.getItem("radio") || "{}"); } catch { return {}; } })();
const S = Object.assign({
  vfo: 97.5e6, mode: "WFM", bw: 200000, step: 100000, auto: true, magnet: true, stereo: true, volume: 70, muted: false,
  sqlOn: false, sql: 10, span: 2048000, contrast: 50, bright: 0, speed: 1, marks: [], nr: 0, notch: false, blank: false, voice: false,
  clean: "auto", fine: true, tone: 0, idle: 120,
}, saved);
if (!MODES[S.mode]) S.mode = "WFM";
if (!(S.vfo >= FMIN && S.vfo < FMAX)) Object.assign(S, { vfo: 97.5e6, mode: "WFM", bw: 200000, step: 100000 });  // left at the end stop by a failed page
// A link to a frequency: …/#7100-LSB (kHz, mode). Used once, then the address is clean again.
function fromLink() {
  const m = /^#(\d{3,7}(?:\.\d{1,3})?)(?:-([A-Z]{2,3}))?$/.exec(location.hash), f = m ? Math.round(m[1] * 1000) : 0;
  if (location.hash) history.replaceState(null, "", location.pathname);
  return f >= FMIN && f < FMAX ? { f, mode: MODES[m[2]] ? m[2] : null } : null;
}
const linked = fromLink();
if (linked) {
  const mode = linked.mode || S.mode;
  Object.assign(S, { vfo: linked.f, mode, bw: MODES[mode][2], step: MODES[mode][4] });
}
if (!(S.sql >= 0)) S.sql = 10;
if (!(S.nr >= 0 && S.nr <= 100)) S.nr = 0;
let center = S.vfo, rate = 2048000, viewC = S.vfo, gains = [], gain = 0, myId = 0, online = false, dongle = true, listeners = 1;
let level = 0, sqOpen = false, isStereo = false, outBand = false, playing = false, clipping = false, autoGain = 0;
let floor = -95, peak = -40, bytes = 0;

let saveTimer;
function save() { clearTimeout(saveTimer); saveTimer = setTimeout(() => localStorage.setItem("radio", JSON.stringify(S)), 400); }

let toastTimer;
function toast(text, sticky) {
  const t = $("toast");
  t.textContent = text; t.hidden = false;
  clearTimeout(toastTimer);
  if (!sticky) toastTimer = setTimeout(() => { t.hidden = true; }, 4000);
}

const mhz = (f, d = 3) => (f / 1e6).toLocaleString("pl-PL", { minimumFractionDigits: d, maximumFractionDigits: Math.max(d, 6) });
const width = (hz) => hz >= 1000 ? (hz / 1000).toLocaleString("pl-PL") + " kHz" : hz + " Hz";

// ------------------------------------------------------------------ connection

let ws, fails = 0, lastSeen = 0;
const send = (m) => { if (ws && ws.readyState === 1) ws.send(m); };

let tried = 0;
function connect() {
  if (asleep || (ws && ws.readyState < 2)) return;
  tried = performance.now();
  ws = new WebSocket((location.protocol === "https:" ? "wss://" : "ws://") + location.host + "/ws");
  ws.binaryType = "arraybuffer";
  ws.onopen = () => { fails = 0; online = true; lastSeen = performance.now(); $("toast").hidden = true; };
  ws.onmessage = (e) => {
    lastSeen = performance.now();
    if (typeof e.data === "string") return onState(JSON.parse(e.data));
    bytes += e.data.byteLength;
    const d = new DataView(e.data), type = d.getUint8(0);
    if (type === 1) onSpectrum(d);
    else if (type === 2 || type === 4) onAudio(d, type);
    else if (type === 3) onMeter(d);
    else if (type === 6) onPicture(d);
  };
  ws.onclose = lostLink;
}
function lostLink() {
    online = false;
    fails++;
    if (/%$/.test($("tvname").textContent)) $("tvname").textContent = `Obrazek (${tv.name}), urwany`;
    tv = null;
    if (fails === 2) toast("Brak połączenia z radiem. Próbuję ponownie…", true);
    if (fails === 5) {  // usually an expired Google login, which only a page load can renew
      toast("Brak połączenia z radiem. ", true);
      const a = document.createElement("a");
      a.href = location.pathname; a.textContent = "Zaloguj się ponownie";
      $("toast").append(a);
    }
    setTimeout(connect, Math.min(hunt ? 2000 : 8000, 500 * 2 ** Math.min(fails, 4)));
}
// A page left open and forgotten would keep the only receiver to itself, and the scanner away.
let napPlaying = false, asleep = false, touched = Date.now(), askedAt = 0;
const ASK = 60;  // seconds to answer
function touch() { touched = Date.now(); if (askedAt && !asleep) { askedAt = 0; $("nap").close(); } }
function wake() {
  asleep = false; askedAt = 0; touched = Date.now();
  $("nap").close();
  fails = 0;
  connect();
}
function nap() {
  asleep = true; napPlaying = playing;
  stop();
  if ($("hunt").open) $("huntend").click();
  if (ws) { ws.onopen = ws.onmessage = ws.onclose = null; ws.close(); }
  online = false;
  $("naptitle").textContent = "Radio uśpione";
  $("naptext").textContent = "Nikt nie dotykał tej strony, więc odbiornik jest wolny dla innych i dla skanera.";
  $("napgo").textContent = "Wznów";
}
setInterval(() => {
  if (asleep) return;
  if (!recAudio.paused) touch();
  // Nobody hears anything while it is stopped, so a quarter of an hour is enough then.
  const limit = (playing || $("hunt").open ? S.idle : Math.min(S.idle, 15)) * 60, idle = (Date.now() - touched) / 1000;
  if (idle < limit) return;
  if (!askedAt) {
    askedAt = Date.now();
    $("naptitle").textContent = "Nadal słuchasz?";
    $("napgo").textContent = "Tak, słucham";
    if (!$("nap").open) $("nap").showModal();
  }
  const left = Math.ceil(ASK - (Date.now() - askedAt) / 1000);
  if (left <= 0) return nap();
  $("naptext").textContent = `Radio uśpi się za ${left} s, żeby nie blokować odbiornika.`;
}, 1000);
for (const k of ["pointerdown", "keydown", "wheel"]) document.addEventListener(k, () => { if (!asleep) touch(); }, { passive: true, capture: true });
$("napgo").onclick = () => { if (!asleep) return touch(); const p = napPlaying; wake(); if (p) start(); };
$("nap").addEventListener("cancel", (e) => { if (asleep) e.preventDefault(); else touch(); });

// When the network dies, closing properly can take a minute: walk away from the old connection instead.
function dropLink() {
  ws.onopen = ws.onmessage = ws.onclose = null;
  ws.close();
  lostLink();
}
setInterval(() => {
  const t = performance.now();
  if (!online) { if (ws && ws.readyState === 0 && t - tried > 8000) dropLink(); return; }
  send("ping " + Math.round(t));
  if (t - lastSeen > (hunt ? 5000 : 20000) && !document.hidden) dropLink();
}, 2500);

function onState(m) {
  if (m.t === "pong") return;
  if (m.t === "signals") return onSignals(m);
  if (m.t === "planes") return onPlanes(m);
  if (m.t === "cw") { morse = m.list; return showSignals(); }
  if (m.t === "tuned") return onTuned(m);
  if (m.t === "voice") return onVoice(m);
  if (m.t === "rds") return onRds(m);
  if (m.t === "digi") { digi = m; return showMeter(); }
  if (m.t === "rtty") return onTty(m);
  if (m.t === "ft8") return onFt(m);
  if (m.t === "tone") { ctcss = m; return showMeter(); }
  if (m.t === "auto") { cleanNow = m; return showClean(); }
  if (m.t === "progress") { $("scan").textContent = `Szukam… ${Math.round(m.done / m.of * 100)}% (zatrzymaj)`; return; }
  const first = m.t === "hello";
  if (first) myId = m.you;
  rate = m.rate; gains = m.gains; gain = m.gain; dongle = m.ok;
  onScan(m.scan);
  listeners = m.clients;
  $("listeners").textContent = m.clients > 1 ? `słuchaczy: ${m.clients}` : "";
  showGain();
  if (!m.ok) toast("Odbiornik jest odłączony od komputera. Czekam, aż wróci.", true);
  else if (!first && $("toast").textContent.startsWith("Odbiornik jest")) $("toast").hidden = true;

  if (first) {
    center = m.center;
    // Alone: go back to my last station. With company: join what they are listening to.
    if (Math.abs(S.vfo - center) > rate * 0.46 && m.clients > 1) { S.vfo = center; applyBand(true); }
    sendAll();
    setFreq(S.vfo, true);
  } else if (m.by !== myId && Math.abs(m.center - center) > 1) {
    center = m.center;
    if (Math.abs(S.vfo - center) > rate * 0.47) follow(); else { if (Math.abs(S.vfo - viewC) > S.span * 0.48) viewC = S.vfo; fixView(); watch(); sendView(); drawAll(); }
  }
}

// Somebody else moved the shared dongle away from my station: go along instead of leaving me with an
// empty screen and silence, and offer the way back.
let before = null, followedAt = -1e9;
function follow() {
  const now = performance.now();
  if (now - followedAt > 15000) before = { f: S.vfo, mode: S.mode, bw: S.bw, step: S.step };
  followedAt = now;
  viewC = center;
  S.vfo = snap(center);
  applyBand(true);
  setFreq(S.vfo, true);
  toast(`Inny słuchacz przestroił radio na ${mhz(S.vfo)} MHz. `);
  clearTimeout(toastTimer);
  toastTimer = setTimeout(() => { $("toast").hidden = true; }, 12000);
  const b = document.createElement("button");
  b.className = "link"; b.textContent = `Wróć na ${mhz(before.f)}`;
  b.onclick = () => { $("toast").hidden = true; followedAt = -1e9; lastBand = bandAt(before.f); setMode(before.mode, before.bw, before.step); setFreq(before.f, true); showBand(); };
  $("toast").append(b);
}

// RDS: what the FM station says about itself. Names that stand still are remembered for the lists.
let digi = null;   // kind of digital transmission
let ctcss = null;  // tone below the voice, by which radios recognise their own
let rds = null, rdsKeep = 0;
const fmKey = (f) => String(Math.round(f / 1e5));
const fmName = (f) => FM_NAMES[fmKey(f)] || (S.fm && S.fm[fmKey(f)]) || "";
const PTY = ["", "wiadomości", "publicystyka", "informacje", "sport", "edukacja", "słuchowisko", "kultura", "nauka", "rozmaitości", "pop", "rock", "muzyka lekka", "lekka klasyka", "klasyka", "inna muzyka", "pogoda", "finanse", "dla dzieci", "społeczne", "religia", "telefony słuchaczy", "podróże", "wypoczynek", "jazz", "country", "muzyka krajowa", "przeboje sprzed lat", "folk", "dokument"];
function onRds(m) {
  if (Math.abs(m.f - S.vfo) > 30e3) return;
  if (!rds || rds.ps !== m.ps) {
    clearTimeout(rdsKeep);
    if (m.ps) rdsKeep = setTimeout(() => { if (rds && rds.ps === m.ps && fmName(m.f) !== m.ps) { (S.fm ||= {})[fmKey(m.f)] = m.ps; save(); showSignals(); } }, 12000);
  }
  rds = m;
  showRds();
}
// Radio teleprinter: the text the server reads out of the two whistling tones.
let ttyAt = 0, ttyLog = "", ttyWhen = 0;
const ttyPlace = () => S.mode === "USB" && !!bandAt(S.vfo)?.tty;
function onTty(m) {
  if (Math.abs(m.f - S.vfo) > 300) return;
  if (Math.abs(m.f - ttyAt) > 300) { ttyLog = ""; ttyAt = m.f; }
  ttyLog = (ttyLog + m.text).replace(/\n{3,}/g, "\n\n").slice(-20000); ttyWhen = Date.now();
  showTty();
}
function showTty() {
  const near = Math.abs(S.vfo - ttyAt) <= 300 && ttyLog, on = (S.mode === "USB" || S.mode === "LSB") && playing && (near || ttyPlace());
  $("ttybox").hidden = !on;
  if (!on) return;
  const box = $("ttytext"), text = near ? ttyLog : "Czekam na tekst. Pojawi się po kilkunastu sekundach, jeśli sygnał jest dość silny.";
  $("ttyfreq").textContent = "Dalekopis " + mhz(S.vfo);
  $("ttycopy").hidden = $("ttyclear").hidden = !near;
  box.classList.toggle("empty", !near);
  if (box.textContent === text) return;
  const end = box.scrollHeight - box.scrollTop - box.clientHeight < 24;
  box.textContent = text;
  if (end) box.scrollTop = box.scrollHeight;
}
$("ttyclear").onclick = () => { ttyLog = ""; showTty(); };
$("ttycopy").onclick = () => navigator.clipboard.writeText(ttyLog).then(() => toast("Tekst skopiowany"), () => toast("Nie udało się skopiować. Zaznacz tekst i skopiuj go ręcznie."));
function showRds() {
  const r = rds && S.mode === "WFM" && Math.abs(rds.f - S.vfo) <= 30e3 && (rds.ps || rds.rt) ? rds : null;
  $("rdsbox").hidden = !r;
  if (!r) return;
  $("rdsname").textContent = r.ps || fmName(r.f);
  $("rdstext").textContent = $("rdstext").title = r.rt;
  $("rdspty").textContent = PTY[r.pty] || "";
}

// Each listener has their own; the server does the work.
const cleanCmd = () => S.clean === "auto" ? `clean 0 0 0 0 1 ${S.tone}` : S.clean === "off" ? "clean 0 0 0 0" : `clean ${S.nr} ${+S.notch} ${+S.blank} ${+S.voice}`;
const sendClean = () => { cleanNow = null; send(cleanCmd()); send("fine " + +S.fine); };
let cleanNow = null;  // what the automatic cleaning is doing at the moment
function showClean() {
  const manual = S.clean === "manual";
  for (const b of $("cleanmodes").children) b.setAttribute("aria-pressed", b.dataset.c === S.clean);
  $("nr").value = S.nr; $("nrout").textContent = S.nr ? S.nr + "%" : "wył.";
  for (const k of ["notch", "blank", "voice"]) $(k).checked = S[k];
  $("nrrow").hidden = !manual;
  $("tonerow").hidden = S.clean !== "auto" || S.mode === "WFM" || S.mode === "CW";
  $("tone").value = S.tone; $("toneout").textContent = !S.tone ? "zwykła" : S.tone > 0 ? `jaśniej ${S.tone}` : `ciemniej ${-S.tone}`;
  $("cleanvoice").hidden = !manual || S.mode === "WFM";
  $("notch").parentNode.hidden = $("voice").parentNode.hidden = S.mode === "CW";  // there the whistle is the signal
  $("fine").checked = S.fine;
  $("finerow").hidden = S.mode !== "USB" && S.mode !== "LSB";
  $("cleanhint").textContent = manual ? S.mode === "WFM" ? "W radiu FM usuwa tylko syk." : S.nr > 70 ? "Mocne odszumianie może zniekształcać głos." : ""
    : S.clean === "off" ? "Dźwięk prosto z odbiornika." : cleanText();
}
function cleanText() {
  const m = cleanNow;
  if (!m || !playing) return "Dobiera się samo do siły sygnału i zakłóceń.";
  const t = [m.nr >= 3 ? `odszumianie ${m.nr}%` : "sygnał czysty"];
  if (m.tones) t.push("usuwa gwizd");
  if (m.clicks > 2) t.push("tłumi trzaski");
  if (m.lift >= 20) t.push("ujmuje basu");
  return "Teraz: " + t.join(", ") + ".";
}
// The server heard that the voice is a little off, which makes it sound metallic.
function onVoice(m) {
  if (!S.fine || Math.round(m.from) !== Math.round(S.vfo) || (S.mode !== "USB" && S.mode !== "LSB")) return;
  const d = Math.round(m.f - S.vfo);
  setFreq(m.f, true);
  if (Math.abs(d) >= 50) toast(`Głos dostrojony o ${d > 0 ? "+" : "−"}${Math.abs(d)} Hz`);
}

function sendAll() {
  if (radar) { send("planes 1"); setTimeout(() => radar && setCenter(1090e6), 300); }
  send("opus " + (opusOk ? 1 : 0));
  decoding = -1;
  askDecode();
  send(`mode ${S.mode} ${S.bw}`);
  send("stereo " + (S.stereo ? 1 : 0));
  sendClean();
  send("sql " + (S.sqlOn ? S.sql : -1));
  send("audio " + (playing || hunt ? 1 : 0));
  sendView();
  watched = undefined; watch();
}

// Drags fire far faster than the server needs: keep only the newest value of each command.
const pending = new Map();
let flushTimer;
function sendSoon(key, msg, ms = 40) {
  pending.set(key, msg);
  if (!flushTimer) flushTimer = setTimeout(() => { flushTimer = 0; for (const m of pending.values()) send(m); pending.clear(); }, ms);
}
const sendView = () => sendSoon("view", hunt ? `view ${hunt.c} ${hunt.s} 1024 4` : `view ${viewC.toFixed(1)} ${S.span.toFixed(1)} ${bins()} ${S.speed}`);
const bins = () => clamp(Math.round($("view").clientWidth), 320, 1600);

// ------------------------------------------------------------------ tuning

function setCenter(f) {
  if (!isFinite(f)) return;
  f = Math.round(clamp(f, FMIN, FMAX));
  if (f === center) return;
  center = f;
  sendSoon("center", "center " + f, 60);
}

function setFreq(f, quiet) {
  if (!isFinite(f)) return;
  if (live && !live.mine) endLive();
  if (tour && !tour.mine) endTour();
  f = Math.round(clamp(f, FMIN, FMAX));
  if (Math.abs(f - S.vfo) > 2000) goLive();
  S.vfo = f;
  if (Math.abs(f - center) > rate * 0.47) { setCenter(f); viewC = f; }
  else if (Math.abs(f - viewC) > S.span * 0.48) viewC = f;
  fixView();
  if (!quiet) applyBand();
  sendSoon("tune", "tune " + f);
  watch();
  showFreq(); showBand(); showMorse(); showRds(); showTty(); sendView(); drawAll(); save();
}
// Channels rarely start at a round number (PMR446: 446.00625), so count steps from a known channel.
function snap(f, n = 0) {
  const b = bandAt(f), o = b && b.mode && S.step === b.step ? b.go : 0;
  return Math.round(o + (Math.round((f - o) / S.step) + n) * S.step);
}
const stepBy = (n) => setFreq(snap(S.vfo, n));

function fixView() {
  S.span = clamp(S.span, 12000, rate);
  const room = (rate - S.span) / 2;
  viewC = clamp(viewC, center - room, center + room);
}

let lastBand = null;
function applyBand(force) {
  const b = bandAt(S.vfo);
  if (b === lastBand && !force) return;
  lastBand = b;
  if (S.auto && b && b.mode) setMode(b.mode, b.bw, b.step);
  showBand();
}

function setMode(m, bw, step) {
  const d = MODES[m];
  S.mode = m;
  S.bw = clamp(bw || d[2], d[0], d[1]);
  S.step = step || d[4];
  if (S.span < S.bw * 3) { S.span = Math.min(rate, S.bw * 10); fixView(); sendView(); showZoom(); }  // e.g. from CB to broadcast FM
  sendSoon("mode", `mode ${m} ${S.bw}`);
  showMode(); showMorse(); showRds(); showTty(); drawAll(); save();
  if (online && !bandAt(S.vfo)) watch();
}
function setBw(v) {
  const d = MODES[S.mode];
  S.bw = clamp(Math.round(v / d[3]) * d[3], d[0], d[1]);
  sendSoon("bw", "bw " + S.bw);
  showMode(); drawAll(); save();
}
// ------------------------------------------------------------------ who is on the air, automatic tuning

let watched, watchId = 0, signals = [], scanning = 0, asked = null, askId = 0;
const sigRows = new Map();
let morse = [], holdList = 0;  // decoded Morse: [frequency, speed, text]
for (const t of ["pointermove", "pointerdown", "wheel"]) $("who").addEventListener(t, () => { holdList = performance.now() + 1500; }, { passive: true });
$("cw").open = !!S.cwOpen;
$("cw").ontoggle = () => { S.cwOpen = $("cw").open; save(); showSignals(); };
let decoding = -1;
function askDecode() {
  const d = S.cwOpen || S.mode === "CW" ? 1 : 0;
  if (d !== decoding && online) send("decode " + (decoding = d));
}
// The tuned station's text has a place of its own and grows there; the server only keeps the last 160 characters.
let cwAt = 0, cwRaw = "", cwLog = "";
$("cwclear").onclick = () => { cwLog = ""; showMorse(); };
function showMorse() {
  askDecode();
  $("cwbox").hidden = S.mode !== "CW";
  if (S.mode !== "CW") return;
  if (Math.abs(S.vfo - cwAt) > 60) { cwAt = S.vfo; cwRaw = cwLog = ""; }
  const m = morseAt(S.vfo), box = $("cwtext");
  if (m && m[2] !== cwRaw) {
    let k = Math.min(cwRaw.length, m[2].length);
    while (k && !cwRaw.endsWith(m[2].slice(0, k))) k--;
    cwLog = (cwLog + (cwRaw && !k ? " … " : "") + m[2].slice(k)).slice(-5000);
    cwRaw = m[2];
  }
  $("cwfreq").textContent = "Morse " + mhz(S.vfo);
  $("cwspeed").textContent = m ? `${m[1]} słów/min` : "";
  const text = cwLog || "Czekam na znaki. Tekst pojawi się po kilkunastu literach.";
  box.classList.toggle("empty", !cwLog);
  if (box.textContent === text) return;
  const end = box.scrollHeight - box.scrollTop - box.clientHeight < 12;  // unless somebody scrolled back to read
  box.textContent = text;
  if (end) box.scrollTop = box.scrollHeight;
}
const morseAt = (f) => morse.reduce((a, m) => (Math.abs(m[0] - f) < Math.min(60, a ? Math.abs(a[0] - f) : 60) ? m : a), null);

// Tell the server what to listen for: the current band, or the received range outside known bands.
function watch() {
  if (live) return;   // the scanner has its own list
  const b = bandAt(S.vfo), known = b && b.mode, key = known ? b.name : b ? "" : `${center} ${S.mode}`;
  if (key === watched) return;
  watched = key;
  signals = [];
  const zones = known ? b.zones : b ? [] : [{ lo: center - rate / 2, hi: center + rate / 2, mode: S.mode, bw: S.bw, step: 0, go: 0 }];
  sendSoon("watch", `watch ${++watchId} ${zones.length} ` + zones.map((z) => `${z.lo} ${z.hi} ${z.mode} ${z.bw} ${z.step} ${z.go}`).join(" "), 120);
  $("whoband").textContent = known ? b.name : "";
  showSignals();
}
const wideBand = () => { const b = bandAt(S.vfo); return b && b.mode && b.hi - b.lo > rate * 0.9 ? b : null; };

// FT8: the server reads the messages, here they become a list of stations and a picture of where they are.
let ft = null;
const ftHeard = new Map();     // call sign -> what is known, for the last hour
function gridPlace(g) { return [(g.charCodeAt(1) - 65) * 10 - 90 + +g[3] + 0.5, (g.charCodeAt(0) - 65) * 20 - 180 + g[2] * 2 + 1]; }
function farAway(lat, lon) {   // great circle from the receiver: kilometres and direction in degrees
  const r = Math.PI / 180, a = HOME[0] * r, b = lat * r, d = (lon - HOME[1]) * r;
  const km = 6371 * Math.acos(clamp(Math.sin(a) * Math.sin(b) + Math.cos(a) * Math.cos(b) * Math.cos(d), -1, 1));
  return [km, (Math.atan2(Math.sin(d) * Math.cos(b), Math.cos(a) * Math.sin(b) - Math.sin(a) * Math.cos(b) * Math.cos(d)) / r + 360) % 360];
}
function onFt(m) {
  const b = FT8.find((q) => Math.abs(q[1] * 1000 - m.f) < 50);
  if (!b) return;
  for (const [, snr, text] of m.list) {
    const w = text.split(" ");
    let from = w[0] === "CQ" ? w.slice(1).find((x) => /\d/.test(x) && /[A-Z]/.test(x) && x.length > 2) : w[1];
    if (!from || from === "<...>" || w.length < 2 || !/\d/.test(from)) continue;
    from = from.replace(/[<>]/g, "");
    const last = w.at(-1), key = from + " " + b[0], s = ftHeard.get(key) || { call: from, band: b[0], land: countryOf(from) };
    if (/^[A-R]{2}\d\d$/.test(last) && last !== "RR73" && w.length > 2) [s.km, s.dir] = farAway(...gridPlace(last));
    s.at = m.at + 15; s.snr = snr; s.text = text;
    ftHeard.set(key, s);
  }
  for (const [k, s] of ftHeard) if (m.at - s.at > 3600) ftHeard.delete(k);
  if (ft) { ft.last = m; ft.n = m.list.length; drawFt(); }
}
function openFt() {
  if (live) endLive();
  if (tour) endTour();
  ft = { was: [S.vfo, S.mode, S.bw, S.step], playing, last: null, n: 0, since: Date.now() };
  document.body.classList.remove("open");
  $("ftsound").checked = false;
  $("ftdlg").showModal();
  const here = FT8.find((q) => Math.abs(q[1] * 1000 - S.vfo) < 50), h = new Date().getHours();
  ftTune(here || FT8.find((q) => q[0] === (S.ft8 || (h > 7 && h < 17 ? "20 m" : "40 m"))));
  if (playing) setVolume(); else start();
  ft.tick = setInterval(drawFt, 5000);
}
function ftTune(b) {
  S.ft8 = b[0]; ft.band = b; ft.last = null; ft.since = Date.now();
  setFreq(b[1] * 1000); setMode("USB", 3000, 100); drawFt();
}
function closeFt() {
  if (!ft) return;
  const f = ft;
  clearInterval(f.tick); ft = null;
  setFreq(f.was[0]); setMode(...f.was.slice(1));
  if (f.playing) setVolume(); else stop();
}
function drawFt() {
  if (!ft) return;
  $("ftbands").replaceChildren(...FT8.map((b) => { const q = document.createElement("button"); q.textContent = b[0]; q.setAttribute("aria-pressed", b === ft.band); q.onclick = () => { ftTune(b); $("ftbands").children[FT8.indexOf(b)].focus(); }; return q; }));
  const all = [...ftHeard.values()].filter((s) => s.band === ft.band[0]).sort((a, b) => b.at - a.at || (b.km || 0) - (a.km || 0)), now = Date.now() / 1000, moved = Math.abs(S.vfo - ft.band[1] * 1000) > 50 || Math.abs(center - S.vfo) > rate * 0.5;
  const top = all.reduce((m, s) => (s.km || 0) > (m?.km || 0) ? s : m, null), lands = new Set(all.map((s) => s.land).filter(Boolean)).size, many = (n, one, few, lot) => `${n} ${n === 1 ? one : n % 10 > 1 && n % 10 < 5 && (n % 100 < 12 || n % 100 > 14) ? few : lot}`;
  $("ftstate").textContent = !online ? "Brak połączenia z radiem." : moved ? "Odbiornik stoi teraz na innej częstotliwości, pewnie przestroił go ktoś inny. Wybierz pasmo jeszcze raz." :
    all.length ? `W ostatniej godzinie: ${many(all.length, "stacja", "stacje", "stacji")} z ${many(lands, "kraju", "krajów", "krajów")}.` + (top ? ` Najdalej: ${top.call}, ${Math.round(top.km).toLocaleString("pl-PL")} km.` : "") :
    ft.last || now * 1000 - ft.since > 45000 ? "Na razie nikogo nie słychać. Spróbuj innego pasma: w dzień zwykle działa 20 m, w nocy 40 i 80 m." : "Słucham. Pierwsze stacje pojawią się w ciągu pół minuty.";
  $("ftlist").replaceChildren(...all.slice(0, 150).map((s) => {
    const row = document.createElement("div"), a = document.createElement("b"), b = document.createElement("span"), c = document.createElement("span"), old = Math.round((now - s.at) / 60);
    a.textContent = s.call; b.textContent = " " + [s.land, s.km && `${Math.round(s.km).toLocaleString("pl-PL")} km ${["N", "NE", "E", "SE", "S", "SW", "W", "NW"][Math.round(s.dir / 45) % 8]}`].filter(Boolean).join(", ");
    c.className = "say"; c.textContent = `${s.text} · ${String(s.snr).replace("-", "−")} dB · ${old < 1 ? "teraz" : old + " min temu"}`;
    row.append(a, b, c); return row;
  }));
  const cv = $("ftpic"), w = cv.clientWidth, dpr = window.devicePixelRatio || 1, g = cv.getContext("2d"), css = getComputedStyle(document.documentElement), col = (n) => css.getPropertyValue(n).trim();
  if (!w) return;
  if (cv.width !== Math.round(w * dpr)) cv.width = cv.height = Math.round(w * dpr);
  g.setTransform(dpr, 0, 0, dpr, 0, 0); g.clearRect(0, 0, w, w);
  const far = top?.km || 0, reach = [1000, 2000, 4000, 8000, 12000, 20000].find((r) => far < r * 0.97) || 20000, R = w / 2 - 16, spot = (km, dir) => [w / 2 + Math.sin(dir * Math.PI / 180) * km / reach * R, w / 2 - Math.cos(dir * Math.PI / 180) * km / reach * R];
  g.font = "12px system-ui, sans-serif"; g.textBaseline = "middle"; g.textAlign = "center"; g.lineWidth = 1;
  for (let i = 1; i <= 4; i++) { g.strokeStyle = col("--line"); g.beginPath(); g.arc(w / 2, w / 2, R * i / 4, 0, 7); g.stroke(); g.fillStyle = col("--dim"); if (i % 2 === 0) g.fillText(`${(reach * i / 4).toLocaleString("pl-PL")} km`, w / 2, w / 2 + R * i / 4 - 9); }
  g.fillStyle = col("--dim"); for (const [t, d] of [["N", 0], ["E", 90], ["S", 180], ["W", 270]]) { const [x, y] = [w / 2 + Math.sin(d * Math.PI / 180) * (R + 9), w / 2 - Math.cos(d * Math.PI / 180) * (R + 9)]; g.fillText(t, x, y); }
  g.fillRect(w / 2 - 2, w / 2 - 2, 4, 4);
  const used = [];
  for (const s of all.filter((q) => q.km)) {
    const [x, y] = spot(s.km, s.dir);
    g.globalAlpha = now - s.at > 300 ? 0.4 : 1; g.fillStyle = col("--amber"); g.beginPath(); g.arc(x, y, 3.5, 0, 7); g.fill();
    const right = x < w - 80, tx = x + (right ? 8 : -8), wide = g.measureText(s.call).width, box = [right ? tx : tx - wide, y - 7, right ? tx + wide : tx, y + 7];
    if (used.some((u) => box[0] < u[2] && box[2] > u[0] && box[1] < u[3] && box[3] > u[1])) continue;     // names never cover one another
    used.push(box); g.textAlign = right ? "left" : "right"; g.fillText(s.call, tx, y);
  }
  g.globalAlpha = 1;
}
$("ftgo").onclick = openFt;
$("ftdlg").onclose = closeFt;
$("ftclose").onclick = () => $("ftdlg").close();
$("ftsound").onchange = () => setVolume();

// Aircraft report their position on 1090 MHz. While the radar is open the receiver stands there and nothing else can be heard.
let radar = null;
// Both can be changed in site.json (metrosdr-setup writes it).
let HOME = [52.23, 21.01];
let CITIES = [["Warszawa", 52.23, 21.01], ["Białystok", 53.13, 23.16], ["Gdańsk", 54.35, 18.65], ["Katowice", 50.26, 19.02], ["Kielce", 50.87, 20.63], ["Kraków", 50.06, 19.94], ["Lublin", 51.25, 22.57], ["Łódź", 51.76, 19.46], ["Olsztyn", 53.78, 20.48], ["Opole", 50.67, 17.92], ["Poznań", 52.41, 16.93], ["Rzeszów", 50.04, 22.0], ["Szczecin", 53.43, 14.55], ["Toruń", 53.01, 18.6], ["Wrocław", 51.11, 17.03], ["Zielona Góra", 51.94, 15.51], ["Berlin", 52.52, 13.4], ["Bratysława", 48.15, 17.11], ["Kijów", 50.45, 30.52], ["Kopenhaga", 55.68, 12.57], ["Praga", 50.08, 14.43], ["Wiedeń", 48.21, 16.37], ["Wilno", 54.69, 25.28]];
const fromHome = (lat, lon) => [(lon - HOME[1]) * 111.32 * Math.cos(HOME[0] * Math.PI / 180), (lat - HOME[0]) * 111.2];   // km east, km north
function openRadar() {
  if (live) endLive();
  if (tour) endTour();
  radar = { was: center, playing, list: [], trails: new Map(), at: performance.now(), rate: 0, on: false, got: false };
  if (playing) stop();
  document.body.classList.remove("open");
  $("radar").showModal();
  send("planes 1"); setCenter(1090e6);
  drawRadar();
}
function closeRadar() {
  if (!radar) return;
  const r = radar;
  radar = null;
  send("planes 0");
  if (Math.abs(center - 1090e6) < 1) setCenter(r.was);
  if (r.playing) start();
}
function onPlanes(m) {
  if (!radar) return;
  radar.list = m.list.map(([id, call, lat, lon, alt, speed, track, climb, age, pos]) => ({ id, call, lat, lon, alt, speed, track, climb, age, pos }));
  radar.rate = m.rate; radar.on = m.on; radar.got = true;
  for (const p of radar.list) {
    if (p.pos < 0 || p.pos > 20) continue;
    const t = radar.trails.get(p.id) || [], [x, y] = fromHome(p.lat, p.lon), l = t[t.length - 1];
    if (!l || Math.hypot(l[0] - x, l[1] - y) > 0.5) t.push([x, y]);
    if (t.length > 400) t.shift();
    radar.trails.set(p.id, t);
  }
  for (const id of radar.trails.keys()) if (!radar.list.some((p) => p.id === id)) radar.trails.delete(id);
  drawRadar();
}
function drawRadar() {
  const cv = $("radarpic"), w = cv.clientWidth, dpr = window.devicePixelRatio || 1, g = cv.getContext("2d"), css = getComputedStyle(document.documentElement), col = (n) => css.getPropertyValue(n).trim();
  if (!w) return;
  if (cv.width !== Math.round(w * dpr)) cv.width = cv.height = Math.round(w * dpr);
  g.setTransform(dpr, 0, 0, dpr, 0, 0); g.clearRect(0, 0, w, w);
  const placed = radar.list.filter((p) => p.pos >= 0 && p.pos < 60).map((p) => { const [x, y] = fromHome(p.lat, p.lon); return { ...p, x, y, d: Math.hypot(x, y) }; });
  const far = Math.max(0, ...placed.map((p) => p.d)), reach = [100, 200, 300, 400, 600].find((r) => far < r * 0.97) || 600, k = (w / 2 - 6) / reach, X = (x) => w / 2 + x * k, Y = (y) => w / 2 - y * k;
  g.font = "12px system-ui, sans-serif"; g.lineWidth = 1; g.textBaseline = "middle";
  for (let i = 1; i <= 4; i++) {
    g.strokeStyle = col("--line"); g.beginPath(); g.arc(w / 2, w / 2, reach * i / 4 * k, 0, 7); g.stroke();
    g.fillStyle = col("--dim"); g.textAlign = "center"; if (i > 1) g.fillText(`${reach * i / 4} km`, w / 2, w / 2 + reach * i / 4 * k - 9);
  }
  g.textAlign = "left";
  for (const [name, la, lo] of CITIES) {
    const [x, y] = fromHome(la, lo);
    if (Math.hypot(x, y) > reach * 0.93) continue;
    g.fillStyle = col("--dim"); g.fillRect(X(x) - 1.5, Y(y) - 1.5, 3, 3); g.fillText(name, X(x) + 6, Y(y));
  }
  g.strokeStyle = col("--amber"); g.globalAlpha = 0.45;
  for (const t of radar.trails.values()) { g.beginPath(); t.forEach(([x, y], i) => i ? g.lineTo(X(x), Y(y)) : g.moveTo(X(x), Y(y))); g.stroke(); }
  g.globalAlpha = 1;
  for (const p of placed) {
    g.save(); g.translate(X(p.x), Y(p.y)); g.rotate(Math.max(p.track, 0) * Math.PI / 180);
    g.fillStyle = col("--amber"); g.globalAlpha = p.pos > 20 ? 0.4 : 1;
    g.beginPath(); g.moveTo(0, -8); g.lineTo(5, 6); g.lineTo(0, 3); g.lineTo(-5, 6); g.fill(); g.restore();
    const right = X(p.x) < w - 80; g.textAlign = right ? "left" : "right"; g.fillStyle = col("--amber"); g.fillText(p.call || p.id, X(p.x) + (right ? 10 : -10), Y(p.y) + 11);
  }
  const where = new Map(placed.map((p) => [p.id, p.d])), dirs = ["N", "NE", "E", "SE", "S", "SW", "W", "NW"];
  $("planes").replaceChildren(...[...radar.list].sort((a, b) => (where.get(a.id) ?? 1e9) - (where.get(b.id) ?? 1e9)).map((p) => {
    const row = document.createElement("div"), a = document.createElement("b"), b = document.createElement("span"), d = where.get(p.id);
    a.textContent = p.call || p.id;
    b.textContent = [d !== undefined && `${Math.round(d)} km stąd`, p.alt > -9999 && `${(p.alt * 0.3048 / 1000).toLocaleString("pl-PL", { maximumFractionDigits: 1 })} km wysoko${p.climb > 300 ? " ↑" : p.climb < -300 ? " ↓" : ""}`,
      p.speed >= 0 && `${Math.round(p.speed * 1.852)} km/h ${dirs[Math.round(p.track / 45) % 8]}`].filter(Boolean).join(", ") || "jeszcze bez położenia";
    row.append(a, b);
    return row;
  }));
  const away = radar.got && !radar.on && performance.now() - radar.at > 3000;
  $("radarback").hidden = !away;
  $("radarstate").textContent = !online ? "Brak połączenia z radiem." : away ? "Odbiornik stoi teraz na innej częstotliwości, pewnie przestroił go ktoś inny." : radar.list.length ? `Widać: ${radar.list.length}. Komunikaty: ${radar.rate} na sekundę.` : "Nasłuchuję na 1090 MHz. Na razie żaden samolot się nie zgłosił.";
}
$("radargo").onclick = openRadar;
$("radar").onclose = closeRadar;
$("radarclose").onclick = () => $("radar").close();
$("radarback").onclick = () => { radar.at = performance.now(); setCenter(1090e6); };

// SSTV: a picture somebody sends as sound, drawn row by row as it comes.
let tv = null;
function onPicture(d) {
  const flags = d.getUint8(1), y0 = d.getUint16(2, true), n = d.getUint16(4, true), w = d.getUint16(6, true), h = d.getUint16(8, true), cv = $("tvpic"), g = cv.getContext("2d");
  if (flags & 1 || !tv) {
    let name = "";
    for (let i = 10; i < 24 && d.getUint8(i); i++) name += String.fromCharCode(d.getUint8(i));
    tv = { name, f: S.vfo, t: new Date() };
    cv.width = w; cv.height = h;
    g.fillStyle = "#222"; g.fillRect(0, 0, w, h);
    $("tvbox").hidden = false;
  }
  if (n) {
    const im = g.createImageData(w, n), src = new Uint8Array(d.buffer, d.byteOffset + 24, n * w * 3);
    for (let i = 0, o = 0; i < src.length; i += 3, o += 4) { im.data[o] = src[i]; im.data[o + 1] = src[i + 1]; im.data[o + 2] = src[i + 2]; im.data[o + 3] = 255; }
    g.putImageData(im, 0, y0);
  }
  $("tvname").textContent = `Obrazek (${tv.name})` + (flags & 2 ? "" : flags & 4 ? ", urwany" : `, ${Math.round((y0 + n) / h * 100)}%`);
}
$("tvclose").onclick = () => { $("tvbox").hidden = true; };
$("tvsave").onclick = () => {
  const a = document.createElement("a"), p = (v) => String(v).padStart(2, "0"), t = tv.t;
  a.href = $("tvpic").toDataURL("image/png");
  a.download = `sstv-${t.getFullYear()}${p(t.getMonth() + 1)}${p(t.getDate())}-${p(t.getHours())}${p(t.getMinutes())}-${Math.round(tv.f / 1000)}kHz.png`;
  a.click();
};

// The scanner while listening: goes round one group of the map and stays wherever somebody talks.
let live = null;
function startLive(name, list) {
  if (live) endLive();
  if (tour) endTour();
  const ranges = [];
  for (const m of list.filter((m) => m.mode === "NFM" || m.mode === "AM").sort((a, b) => a.f - b.f)) {
    const r = ranges[ranges.length - 1];
    if (r && m.f - r[0].f < 1.7e6 && r.length < 16) r.push(m); else ranges.push([m]);
  }
  if (!ranges.length) return toast("W tej grupie nie ma kanałów głosowych.");
  live = { name, ranges, at: -1, since: 0, n: list.length, on: null, last: 0, heard: 0, skip: new Map(), mine: false, was: { f: S.vfo, mode: S.mode, bw: S.bw, step: S.step } };
  document.body.classList.remove("open");
  if (!playing) start();
  sendSoon("sql", "sql 8");      // silent between the conversations
  nextRange();
}
function nextRange() {
  const l = live, r = l.ranges[l.at = (l.at + 1) % l.ranges.length];
  let c = (r[0].f + r[r.length - 1].f) / 2;
  while (r.some((m) => Math.abs(m.f - c) < 15e3)) c += 5e3;   // the middle is where the receiver hears itself
  l.on = null; l.since = performance.now();
  setCenter(c); viewC = c; fixView(); sendView(); drawAll();
  signals = [];
  sendSoon("watch", `watch ${++watchId} ${r.length} ` + r.map((m) => `${m.f - m.bw / 2} ${m.f + m.bw / 2} ${m.mode} ${m.bw} ${m.mode === "AM" ? 0 : 12500} ${m.f}`).join(" "), 120);
  showLive();
}
function liveTick() {
  const l = live, now = performance.now();
  if (!l) return;
  if (!playing || !online) return endLive();
  if (l.on) { if (now - l.last > 4000) { l.on = null; l.since = now - 1500; showLive(); } return; }
  if (l.ranges.length > 1 && now - l.since > 2600) nextRange();
}
setInterval(liveTick, 250);
function liveSignals() {
  const l = live, now = performance.now(), r = l.ranges[l.at], up = [];
  for (const s of signals) {
    const m = r.find((q) => Math.abs(q.f - s.f) < 3000);
    if (!m || s.age >= 1 || s.snr < 8) continue;
    if (now < (l.skip.get(m.f) || 0)) continue;
    if (l.on === m) l.last = now;
    up.push([s.snr, m]);
  }
  if (l.on || !up.length) return;
  l.on = up.sort((a, b) => b[0] - a[0])[0][1]; l.last = now; l.heard++;
  l.mine = true; goMark(l.on); l.mine = false;
  showLive();
}
function skipLive() {   // a channel that never falls silent: leave it alone for ten minutes
  if (!live || !live.on) return;
  live.skip.set(live.on.f, performance.now() + 600000);
  live.on = null; live.since = performance.now() - 1500;
  showLive();
}
function endLive() {
  if (!live) return;
  live = null; watched = null;
  sendSoon("sql", "sql " + (S.sqlOn ? S.sql : -1));
  showLive(); watch();
}
function showLive() {
  $("livebox").hidden = !live && !tour;
  $("liveskip").textContent = tour ? "Dalej" : "Pomiń"; $("liveskip").title = tour ? "" : "Omijaj ten kanał przez 10 minut";
  $("livestop").textContent = tour ? "Zostań tutaj" : "Zakończ";
  if (tour) {
    const all = tourList();
    $("livename").textContent = tour.on ? `${mhz(tour.on)} MHz` : "Czekam na rozmowę";
    $("livetext").textContent = tour.on ? `przegląd: ${Math.max(1, all.findIndex((s) => Math.abs(s.f - tour.on) < 1000) + 1)} z ${Math.max(1, all.length)}` : "";
    $("liveskip").hidden = !tour.on;
    return;
  }
  if (!live) return;
  $("livename").textContent = live.on ? live.on.name : `Skanuję: ${live.name}`;
  $("livetext").textContent = live.on ? mhz(live.on.f) + " MHz" : live.heard ? `rozmów: ${live.heard}` : "";
  $("liveskip").hidden = !live.on;
}

// The tour: a dozen seconds of every conversation the band holds right now, up the band and round again.
const TOUR = 12000;
let tour = null;
const tourList = () => signals.filter((s) => s.mode !== "CW" && s.age < 10).sort((a, b) => a.f - b.f);
function startTour() {
  if (live) endLive();
  tour = { on: 0, since: 0, last: 0, mine: false };
  document.body.classList.remove("open");
  if (!playing) start();
  nextTour();
}
function nextTour() {
  const l = tourList(), s = l.find((s) => s.f > tour.on + 1000) || l[0];
  tour.since = tour.last = performance.now();
  if (!s) { tour.on = 0; return showLive(); }
  tour.on = s.f;
  if (Math.abs(s.f - S.vfo) > 100 || s.mode !== S.mode) { tour.mine = true; goSignal(s); tour.mine = false; }
  showLive();
}
function endTour() { tour = null; showLive(); }
setInterval(() => {
  if (!tour) return;
  if (!playing || !online) { if (performance.now() - tour.since > 3000) endTour(); return; }
  const now = performance.now(), l = tourList();
  if (l.some((s) => Math.abs(s.f - tour.on) < 1000)) tour.last = now;
  if (now - tour.since > TOUR || now - tour.last > 3000) nextTour(); else showLive();
}, 500);

function onSignals(m) {
  if (m.id !== watchId) return;
  signals = m.list.map(([f, mode, snr, age]) => ({ f, mode, snr, age, now: age < 3 }));
  if (live) liveSignals();
  showSignals();
}
const short = (f) => (f / 1e6).toLocaleString("pl-PL", { maximumFractionDigits: 1 });
function ago(s) { return s < 3 ? "teraz" : s < 90 ? `${s} s temu` : `${Math.round(s / 60)} min temu`; }

function showSignals() {
  const keep = new Set(), rows = [];
  for (const s of signals) {
    // Reuse rows, otherwise the one under the mouse would be replaced in the middle of a click.
    const key = [...sigRows.keys()].find((k) => { const o = sigRows.get(k).s; return !keep.has(k) && o.mode === s.mode && Math.abs(o.f - s.f) < (MODES[s.mode][3] > 400 ? 500 : 400); }) ?? {};
    let r = sigRows.get(key);
    if (!r) {
      const el = document.createElement("button"), name = document.createElement("span"), text = document.createElement("q"), bar = document.createElement("u"), fill = document.createElement("i"), when = document.createElement("small");
      el.className = "item sig"; bar.append(fill); el.append(name, bar, when, text);
      r = { el, name, fill, when, text, snr: s.snr };
      el.onclick = () => { goSignal(r.s); document.body.classList.remove("open"); el.blur(); };
      sigRows.set(key, r);
    }
    keep.add(key);
    r.s = s;
    r.snr += (s.snr - r.snr) * 0.3;  // steady, so that fading does not shuffle the list all the time
    rows.push(r);
    const on = Math.abs(s.f - S.vfo) < Math.max(150, S.bw / 4), m = s.mode === "CW" && morseAt(s.f);
    r.text.hidden = !m;
    if (m) r.text.textContent = m[2].slice(-56);
    const fm = s.mode === "WFM" && fmName(s.f), who = onMap(s.f, clamp(MODES[s.mode][2] / 4, 100, 3500)) || (fm ? { name: fm } : null);
    r.name.textContent = mhz(s.f) + (who ? " " + who.name : ""); r.el.title = who ? who.name : "";
    r.fill.style.width = clamp(r.snr / 45 * 100, 4, 100) + "%";
    const listed = s.mode === "WFM" && !s.now;  // a broadcast station found by the scan is still there
    r.when.textContent = listed ? "" : ago(s.age);
    r.el.classList.toggle("now", s.now || listed);
    r.el.classList.toggle("on", on);
    r.live = s.now || listed;
    r.el.setAttribute("aria-label", `${mhz(s.f)} MHz, ${who ? who.name + ", " : ""}${ago(s.age)}`);
  }
  for (const [k, r] of sigRows) if (!keep.has(k)) { r.el.remove(); sigRows.delete(k); }
  // On the air now first, strongest on top. Rows do not move while someone is aiming at one.
  const still = performance.now() < holdList;
  rows.sort((a, b) => b.live - a.live || b.snr - a.snr);
  for (const [box, cw] of [[$("signals"), false], [$("cwlist"), true]]) {
    let at = box.firstChild;
    for (const r of rows) {
      if ((r.s.mode === "CW") !== cw) continue;
      if (still) { if (r.el.parentNode !== box) box.append(r.el); }
      else if (r.el === at) at = at.nextSibling;
      else box.insertBefore(r.el, at);
    }
  }
  const codes = rows.filter((r) => r.s.mode === "CW").length, others = rows.length - codes;
  $("cw").hidden = !codes && !(bandAt(S.vfo)?.zones || []).some((z) => z.mode === "CW");
  $("cwcount").textContent = codes || "";
  showMorse();
  const b = bandAt(S.vfo), wide = wideBand();
  $("whohint").textContent = b && !b.mode ? "To pasmo jest cyfrowe, nie ma tu czego słuchać."
    : !online ? "" : (others ? "" : codes ? "Teraz słychać tylko Morse'a. " : "Na razie cisza. ") + (wide ? `Pilnuję tylko widocznego fragmentu, od ${short(Math.max(b.lo, center - rate / 2))} do ${short(Math.min(b.hi, center + rate / 2))} MHz.` : others ? "" : "Pilnuję całego pasma, sygnał pojawi się tutaj.");
  $("scan").hidden = !wide;
  $("tourgo").hidden = !!tour || tourList().length < 2;
  $("prev").disabled = $("next").disabled = !seekable().length;
}

function goSignal(s) {
  const b = bandAt(s.f), z = b && b.zones.find((q) => q.mode === s.mode);
  lastBand = b;
  if (s.mode !== S.mode) setMode(s.mode, z && z.bw, z && z.step);
  setFreq(s.f, true);
  showBand(); showSignals();
}
// Morse stations are skipped unless somebody is interested in them.
const seekable = () => signals.filter((s) => s.mode !== "CW" || S.cwOpen || S.mode === "CW").sort((a, b) => a.f - b.f);
function seek(dir) {
  const gap = Math.max(200, S.bw / 4), list = dir > 0 ? seekable() : seekable().reverse();
  const s = list.find((q) => (q.f - S.vfo) * dir > gap) || list[0];
  if (s) goSignal(s);
}

// The server looks at the spectrum around `f` and answers with the exact frequency of the signal there.
function autotune(f, range, loud) {
  const b = bandAt(f), z = b && b.mode ? b.zones.find((q) => q.mode === S.mode) || {} : {};
  asked = { id: ++askId, vfo: S.vfo, loud };
  sendSoon("autotune", `autotune ${askId} ${Math.round(f)} ${Math.round(range)} ${z.step || 0} ${z.go || 0}`, 90);
}
function onTuned(m) {
  if (!asked || m.id !== asked.id || asked.vfo !== S.vfo) return;
  if (m.f) { if (m.f !== S.vfo) setFreq(m.f, true); else if (asked.loud) toast("Radio jest już dostrojone"); }
  else if (asked.loud) toast("Nie widzę tu żadnego sygnału");
  asked = null;
}
const TUNE_RANGE = { WFM: 300000, NFM: 25000, AM: 10000, DSB: 10000, USB: 4000, LSB: 4000, CW: 2000 };

function onScan(by) {
  if (by === scanning) return;
  const mine = scanning === myId;
  scanning = by;
  $("scan").textContent = by === myId && by ? "Szukam… (zatrzymaj)" : "Przeszukaj całe pasmo";
  $("scan").disabled = !!by && by !== myId;
  if (by && by !== myId) toast("Ktoś przeszukuje pasmo. Dźwięk zaraz wróci.", true);
  else if (!by) {
    if (!mine) $("toast").hidden = true;
    else toast(signals.length ? `Znalezione sygnały: ${signals.length}` : "Nic nie znalazłem");
  }
}

function goBand(b, f, keepView) {
  lastBand = b;
  if (b.mode) setMode(b.mode, b.bw, b.step);
  const fit = clamp((b.hi - b.lo) * 1.15, 12000, rate);  // show the whole band, but not the empty space around it
  if (keepView) { setFreq(f, true); return showBand(); }
  S.span = b.hi - b.lo < rate * 0.9 ? fit : rate;
  setFreq(f || b.go, true);
  if (fit < rate) { viewC = (b.lo + b.hi) / 2; fixView(); sendView(); drawAll(); }
  showZoom();
  showBand();
  if (!f) $("who").scrollIntoView({ block: "nearest", behavior: "smooth" });
}
function setSpan(span, anchor = S.vfo) {
  const k = clamp(span, 12000, rate) / S.span;
  viewC = anchor + (viewC - anchor) * k;
  S.span *= k;
  fixView(); sendView(); drawAll(); save();
  showZoom();
}
const showZoom = () => { $("zoom").value = 100 * Math.log(rate / S.span) / Math.log(rate / 12000); };
// Pan the picture; past the edge of the received band the whole receiver moves along.
function pan(c) {
  if (!isFinite(c)) return;  // no picture to drag
  const room = (rate - S.span) / 2;
  if (c < center - room) setCenter(c + room);
  else if (c > center + room) setCenter(c - room);
  viewC = c;
  fixView();
  if (Math.abs(S.vfo - center) > rate * 0.47) {
    S.vfo = clamp(snap(viewC), FMIN, FMAX);
    applyBand();
    sendSoon("tune", "tune " + S.vfo);
    showFreq(); save();
  }
  sendView(); drawAll();
}

function passband() {
  const h = S.bw / 2;
  return S.mode === "USB" ? [100, 100 + S.bw] : S.mode === "LSB" ? [-100 - S.bw, -100] : [-h, h];
}

// ------------------------------------------------------------------ audio

const STEP = [7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
  130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598, 658, 724, 796, 876, 963, 1060, 1166, 1282,
  1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493,
  10442, 11487, 12635, 13899, 15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767];
const INDEX = [-1, -1, -1, -1, 2, 4, 6, 8];
let ctx, node, volume, opus, opusOk = false, stamp = 0, audioInfo = {};

const opusConfig = { codec: "opus", sampleRate: 48000, numberOfChannels: 2 };
async function checkOpus() {
  try { opusOk = "AudioDecoder" in window && (await AudioDecoder.isConfigSupported(opusConfig)).supported; } catch { opusOk = false; }
}
function noOpus(e) { console.warn("Opus:", e); opusOk = false; opus = null; send("opus 0"); }  // fall back to ADPCM
function openOpus() {
  opus = new AudioDecoder({
    output(a) {
      const n = a.numberOfFrames, ch = [new Float32Array(n), a.numberOfChannels > 1 ? new Float32Array(n) : null];
      try {
        a.copyTo(ch[0], { planeIndex: 0, format: "f32-planar" });
        if (ch[1]) a.copyTo(ch[1], { planeIndex: 1, format: "f32-planar" });
      } catch (e) { return noOpus(e); }
      const r = a.sampleRate;
      a.close();
      feed(r, n, ch[0], ch[1]);
    },
    error: noOpus,
  });
  opus.configure(opusConfig);
}
const feed = (r, n, l, right) => node && node.port.postMessage({ rate: r, n, l, r: right }, [l, right].filter(Boolean).map((x) => x.buffer));

// The last quarter of an hour stays in the browser, as it came: for hearing something again and for saving it.
// Playback from the tape is paced by the packets still arriving, one for one. With the noise gate on it skips
// the silences, so it catches up with the live sound by itself.
const TAPE = 45000;                 // packets, 20 ms each
let tape = [], tapeOff = 0;         // tapeOff: how many have been dropped from the front
let tapeAt = null, held = false, quiet = 0;   // position while behind (counted from the very first packet), null = live
const loudAt = (p) => !(p.d.getUint8(1) & 16);
function onAudio(d, type) {
  if (!node || !playing) return;
  tape.push({ d, type, t: Date.now(), f: S.vfo, m: S.mode });
  if (tape.length > TAPE + 500) { tape.splice(0, 500); tapeOff += 500; }
  if (tapeAt === null) return playPacket(d, type);
  if (held) return;
  tapeAt = Math.max(tapeAt, tapeOff);
  let p = tape[tapeAt - tapeOff];
  quiet = p && !loudAt(p) ? quiet + 1 : 0;
  while (quiet > 25 && p && !loudAt(p)) p = tape[++tapeAt - tapeOff];
  if (!p || tapeAt - tapeOff >= tape.length - 2) return goLive();
  tapeAt++;
  playPacket(p.d, p.type);
}
function goLive() {
  if (tapeAt === null) return;
  tapeAt = null; held = false; quiet = 0;
  if (node) node.port.postMessage({ flush: true });
  showTape();
}
function goBack(s) {
  if (!tape.length) return;
  const from = tapeAt === null ? tapeOff + tape.length : tapeAt;
  tapeAt = Math.max(tapeOff, from - s * 50); held = false; quiet = 0;
  node.port.postMessage({ flush: true });
  showTape();
}
function hold() {
  if (held) held = false;
  else { if (tapeAt === null) tapeAt = tapeOff + tape.length; held = true; node.port.postMessage({ flush: true }); }
  showTape();
}
function showTape() {
  const behind = tapeAt !== null, p = behind && tape[Math.max(0, tapeAt - tapeOff)];
  $("tapebar").classList.toggle("behind", behind);
  $("tapelive").textContent = behind ? "Na żywo" : "● Na żywo";
  $("tapelive").disabled = !behind;
  $("tapehold").textContent = held ? "Wznów" : "Pauza";
  $("tapetime").textContent = behind ? `−${mins(p ? (Date.now() - p.t) / 1000 : 0)}` : "";
}
setInterval(() => { if (playing && tapeAt !== null) showTape(); }, 500);

// Ogg Opus file straight from the received packets; long silences are cut to half a second.
const OGG_CRC = Uint32Array.from({ length: 256 }, (_, i) => { let c = i << 24; for (let k = 0; k < 8; k++) c = c & 0x80000000 ? c << 1 ^ 0x04c11db7 : c << 1; return c; });
function oggOpus(packets) {
  const parts = [];
  let seq = 0;
  const page = (ps, granule, flags) => {
    const lace = ps.flatMap((p) => [...Array(Math.floor(p.length / 255)).fill(255), p.length % 255]);
    const o = new Uint8Array(27 + lace.length + ps.reduce((n, p) => n + p.length, 0)), v = new DataView(o.buffer);
    o.set([79, 103, 103, 83, 0, flags]);
    v.setUint32(6, granule, true); v.setUint32(14, 1, true); v.setUint32(18, seq++, true);
    o[26] = lace.length; o.set(lace, 27);
    let at = 27 + lace.length, c = 0;
    for (const p of ps) { o.set(p, at); at += p.length; }
    for (const b of o) c = c << 8 ^ OGG_CRC[c >>> 24 ^ b];
    v.setUint32(22, c >>> 0, true);
    parts.push(o);
  };
  const text = (s) => new TextEncoder().encode(s), head = new Uint8Array(19), v = new DataView(head.buffer);
  head.set(text("OpusHead")); head[8] = 1; head[9] = 2; v.setUint16(10, 312, true); v.setUint32(12, 48000, true);
  page([head], 0, 2);
  page([Uint8Array.from([...text("OpusTags"), 8, 0, 0, 0, ...text("metrosdr"), 0, 0, 0, 0])], 0, 0);
  for (let i = 0; i < packets.length; i += 25) page(packets.slice(i, i + 25), Math.min(i + 25, packets.length) * 960, i + 25 >= packets.length ? 4 : 0);
  return new Blob(parts, { type: "audio/ogg" });
}
function saveTape(minutes) {
  const list = tape.slice(-minutes * 3000).filter((p) => p.type === 4), out = [];
  let still = 0;
  for (const p of list) {
    if (loudAt(p)) { still = 0; out.push(new Uint8Array(p.d.buffer, 8)); }
    else if (++still <= 25) out.push(Uint8Array.of(0xf8, 0xff, 0xfe));   // a packet of silence
  }
  if (!out.some((p) => p.length > 3)) return toast(opusOk ? "Nie ma jeszcze czego zapisać." : "Ta przeglądarka nie obsługuje zapisu.");
  const last = list[list.length - 1], t = new Date(list[0].t), z = (n) => String(n).padStart(2, "0"), a = document.createElement("a");
  a.href = URL.createObjectURL(oggOpus(out));
  a.download = `radio ${t.getFullYear()}-${z(t.getMonth() + 1)}-${z(t.getDate())} ${z(t.getHours())}.${z(t.getMinutes())} ${(last.f / 1e6).toFixed(3)} MHz.opus`;
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 60000);
}

function playPacket(d, type) {
  const flags = d.getUint8(1), ch = flags & 15, n = d.getUint16(2, true), r = d.getUint32(4, true);
  if (flags & 16) return feed(opusOk ? 48000 : r, opusOk ? n * 48000 / r : n, null, null);
  if (type === 4) {
    if (!opus) openOpus();
    opus.decode(new EncodedAudioChunk({ type: "key", timestamp: stamp, data: new Uint8Array(d.buffer, 8) }));
    stamp += 20000;
    return;
  }
  const out = [];
  let pos = 8 + 4 * ch;
  for (let k = 0; k < ch; k++) {
    let pred = d.getInt16(8 + 4 * k, true), idx = d.getUint8(10 + 4 * k);
    const o = new Float32Array(n);
    for (let i = 0; i < n; i++) {
      const b = d.getUint8(pos + (i >> 1)), c = i & 1 ? b >> 4 : b & 15, s = STEP[idx];
      const v = (s >> 3) + (c & 4 ? s : 0) + (c & 2 ? s >> 1 : 0) + (c & 1 ? s >> 2 : 0);
      pred = clamp(c & 8 ? pred - v : pred + v, -32768, 32767);
      idx = clamp(idx + INDEX[c & 7], 0, 88);
      o[i] = pred / 32768;
    }
    out.push(o);
    pos += n >> 1;
  }
  feed(r, n, out[0], out[1]);
}

let shown = "";
function nowPlaying() {
  if (!("mediaSession" in navigator) || !window.MediaMetadata) return;
  const m = onMap(S.vfo), title = (m && m.name) || (S.mode === "WFM" && fmName(S.vfo)) || mhz(S.vfo) + " MHz";
  if (title !== shown) { shown = title; navigator.mediaSession.metadata = new MediaMetadata({ title, artist: "MetroSDR", album: mhz(S.vfo) + " MHz" }); }
  navigator.mediaSession.playbackState = playing ? "playing" : "paused";
}
for (const [what, go] of [["play", () => { if (!playing) start(); }], ["pause", () => { if (playing) stop(); }], ["stop", () => { if (playing) stop(); }], ["previoustrack", () => $("prev").click()], ["nexttrack", () => $("next").click()]]) {
  try { navigator.mediaSession?.setActionHandler(what, go); } catch { /* not known here */ }
}
async function start() {
  // A phone should treat this as music: play on with the screen off, show it on the lock screen.
  try { if (navigator.audioSession) navigator.audioSession.type = "playback"; } catch { /* older browsers */ }
  try {
    if (!ctx) {
      ctx = new (window.AudioContext || window.webkitAudioContext)({ latencyHint: "playback" });
      await ctx.audioWorklet.addModule("worklet.js" + VERSION);
      node = new AudioWorkletNode(ctx, "player", { numberOfInputs: 0, outputChannelCount: [2] });
      node.port.onmessage = (e) => { audioInfo = e.data; };
      volume = ctx.createGain();
      node.connect(volume).connect(ctx.destination);
    }
    await ctx.resume();
  } catch (e) {
    console.error(e);
    toast("Przeglądarka nie uruchomiła dźwięku: " + e.message);
    return;
  }
  playing = true;
  document.body.classList.add("playing"); nowPlaying(); showTty();
  $("play").setAttribute("aria-label", "Stop");
  setVolume();
  node.port.postMessage({ flush: true });
  send("audio 1");
  showTape();
}
function stop() {
  playing = false;
  tapeAt = null; held = false;
  document.body.classList.remove("playing"); nowPlaying(); showTty();
  $("play").setAttribute("aria-label", "Start");
  send("audio 0");
  if (node) node.port.postMessage({ flush: true });
  if (ctx) ctx.suspend();
  level = 0; isStereo = false; showMeter();
}
function setVolume() {
  document.body.classList.toggle("muted", S.muted);
  if (volume) volume.gain.setTargetAtTime(S.muted || (ft && !$("ftsound").checked) ? 0 : (S.volume / 100) ** 2 * 1.6, ctx.currentTime, 0.02);
  save();
}

function onMeter(d) {
  const f = d.getUint8(1);
  sqOpen = !!(f & 1); outBand = !!(f & 2); isStereo = !!(f & 4); clipping = !!(f & 8);
  const ag = d.getInt16(2, true);
  if (ag !== autoGain) { autoGain = ag; showGain(); }
  level = d.getFloat32(4, true);
  showMeter();
}

// ------------------------------------------------------------------ interference meter

// Average level of the noise and hum in a wide piece of spectrum, corrected for the receiver's gain, against
// the level at the start. For walking around the house with a phone and switching things off one by one.
let hunt = null, awake = null;
function startHunt() {
  const w = Math.min(800000, rate * 0.9), room = rate * 0.47 - w / 2;
  hunt = { c: Math.round(clamp(viewC, center - room, center + room)), s: w, at: center, p: null, n: 0, ref: null, now: null, log: [], seen: performance.now() };
  $("huntrange").textContent = `${mhz(hunt.c - w / 2)}–${mhz(hunt.c + w / 2)} MHz`;
  send("audio 1");  // the gain only comes along with the sound
  sendView(); showHunt();
}
function hunting(a, s, b) {
  if (Math.abs(a + s / 2 - hunt.c) > 5000 || Math.abs(s - hunt.s) > 5000) return;  // still the old view
  const g = (gain < 0 ? autoGain : gain) / 10, h = hunt;
  if (gain < 0 && !autoGain && ++h.n < 8) return;
  h.p ||= new Float64Array(b.length);
  const first = !h.log.length;
  for (let i = 0; i < b.length; i++) { const v = 10 ** ((b[i] / 2 - 120 - g) / 10); h.p[i] += (v - h.p[i]) * (first ? 1 : 0.3); }
  const q = Float64Array.from(h.p).sort(), lo = q.length * 0.25 | 0, hi = q.length * 0.95 | 0;  // the strongest few may be stations
  let sum = 0;
  for (let i = lo; i < hi; i++) sum += q[i];
  h.now = 10 * Math.log10(sum / (hi - lo) + 1e-20);
  h.seen = performance.now();
  h.log.push([h.seen, h.now]);
  while (h.seen - h.log[0][0] > 60000) h.log.shift();
  if (h.ref === null && h.log.length >= 20) zeroHunt();
  showHunt();
}
function zeroHunt() {
  const last = hunt.log.slice(-12).map((x) => x[1]).sort((a, b) => a - b);
  if (last.length) hunt.ref = last[last.length >> 1];
  showHunt();
}
function showHunt() {
  const h = hunt, lost = !online || performance.now() - h.seen > 2500, d = h.ref === null ? 0 : Math.round(h.now - h.ref), el = $("huntlevel");
  $("huntword").textContent = lost ? "Brak połączenia z radiem" : h.ref === null ? "Mierzę poziom początkowy…" : d <= -3 ? "Ciszej niż na początku" : d >= 3 ? "Głośniej niż na początku" : "Bez zmian";
  el.textContent = lost || h.ref === null ? "–" : `${d > 0 ? "+" : d < 0 ? "−" : ""}${Math.abs(d)} dB`;
  el.className = lost ? "" : d <= -3 ? "less" : d >= 3 ? "more" : "";
  $("huntzero").disabled = h.ref === null;
  const c = $("huntplot"), k = Math.min(2, devicePixelRatio || 1), w = c.clientWidth, H = c.clientHeight, g = c.getContext("2d");
  if (c.width !== Math.round(w * k)) c.width = Math.round(w * k);
  if (c.height !== Math.round(H * k)) c.height = Math.round(H * k);
  g.setTransform(k, 0, 0, k, 0, 0);
  g.clearRect(0, 0, w, H);
  if (h.ref === null) return;
  const y = (v) => clamp((10 - (v - h.ref)) / 40 * H, 2, H - 2);  // +10 to -30 dB
  g.font = "12px system-ui"; g.fillStyle = "#8b97a8"; g.strokeStyle = "#262e3a"; g.lineWidth = 1;
  for (const v of [0, -10, -20]) { const t = Math.round(y(h.ref + v)) + 0.5; g.beginPath(); g.moveTo(34, t); g.lineTo(w, t); g.stroke(); g.fillText(v ? "−" + -v : "0", 4, t + 4); }
  g.strokeStyle = "#ffb454"; g.lineWidth = 2; g.beginPath();
  const t = performance.now();
  let old = 0;
  for (const [at, v] of h.log) { const x = w - (t - at) / 60000 * (w - 34); if (x >= 34) { if (at - old > 1500) g.moveTo(x, y(v)); else g.lineTo(x, y(v)); } old = at; }
  g.stroke();
}
$("huntgo").onclick = () => {
  document.body.classList.remove("open");
  $("hunt").showModal(); startHunt();
  navigator.wakeLock?.request("screen").then((l) => { if (hunt) awake = l; else l.release(); }, () => {});
};
$("huntzero").onclick = zeroHunt;
$("huntend").onclick = () => $("hunt").close();
$("hunt").onclose = () => { hunt = null; awake?.release(); awake = null; send("audio " + (playing ? 1 : 0)); sendView(); drawAll(); };
$("hunt").addEventListener("keydown", (e) => e.stopPropagation());
setInterval(() => {
  if (!hunt) return;
  if (hunt.at !== center) { startHunt(); toast("Radio przestrojono. Mierzę od nowa."); } else showHunt();
}, 500);

// ------------------------------------------------------------------ spectrum and waterfall

const spec = $("spec").getContext("2d"), axis = $("axis").getContext("2d"), fall = $("fall").getContext("2d", { alpha: false });
const ROWS = 900;
const rows = [];           // newest last: { a: start Hz, s: span Hz, b: bytes }
let trace = null, W = 0, dpr = 1, dirty = true, newRows = 0, shownLow = -100, shownHigh = -40;

const PALETTE = (() => {
  const stops = [[0, 6, 8, 20], [0.18, 12, 26, 84], [0.38, 18, 92, 168], [0.55, 40, 180, 190], [0.7, 240, 220, 90], [0.85, 245, 110, 40], [1, 255, 245, 235]];
  const p = new Uint32Array(256);
  for (let i = 0; i < 256; i++) {
    const t = i / 255, k = Math.max(1, stops.findIndex((s) => s[0] >= t)), [a, b] = [stops[k - 1], stops[k]], u = (t - a[0]) / (b[0] - a[0]);
    const c = (j) => Math.round(a[j] + (b[j] - a[j]) * u);
    p[i] = 0xff000000 | c(3) << 16 | c(2) << 8 | c(1);
  }
  return p;
})();
let lut = new Uint32Array(256);
function makeLut() {
  for (let i = 0; i < 256; i++) lut[i] = i ? PALETTE[clamp(Math.round((i / 2 - 120 - shownLow) / (shownHigh - shownLow) * 255), 0, 255)] : 0xff140c0c;
}

function onSpectrum(d) {
  const n = d.getUint16(2, true), a = d.getFloat64(4, true), s = d.getFloat64(12, true), b = new Uint8Array(d.buffer, 20, n);
  if (hunt) return hunting(a, s, b);
  rows.push({ a, s, b });
  if (rows.length > ROWS) rows.shift();
  newRows++;
  if (!trace || trace.b.length !== n || trace.a !== a || trace.s !== s) trace = { a, s, b: Float32Array.from(b) };
  else for (let i = 0; i < n; i++) trace.b[i] += (b[i] - trace.b[i]) * (b[i] > trace.b[i] ? 0.6 : 0.25);

  // Follow the noise floor and the strongest signal so nobody has to set levels by hand.
  const sorted = b.filter((v) => v).sort();
  if (sorted.length > 20) {
    const f = sorted[sorted.length * 0.25 | 0] / 2 - 120, p = sorted[sorted.length - 3] / 2 - 120, k = Math.abs(f - floor) > 12 ? 0.3 : 0.04;
    floor += (f - floor) * k;
    peak += (p - peak) * (p > peak ? 0.3 : 0.01);
  }
  schedule();
}

let frame = 0;
function schedule() { if (!frame) frame = requestAnimationFrame(draw); }
function drawAll() { dirty = true; schedule(); }

function resize() {
  dpr = Math.min(2, window.devicePixelRatio || 1);
  W = $("view").clientWidth;
  for (const id of ["spec", "axis", "fall"]) {
    const c = $(id), k = id === "fall" ? 1 : dpr;  // the waterfall needs no extra pixels
    c.width = Math.max(1, Math.round(c.clientWidth * k)); c.height = Math.max(1, Math.round(c.clientHeight * k));
  }
  sendView(); drawAll();
}
const xOf = (f) => (f - viewC + S.span / 2) / S.span * W;
const fOf = (x) => viewC - S.span / 2 + x / W * S.span;

function paintRow(px, off, w, r) {
  const n = r.b.length, k = S.span / w / r.s * n, p0 = (viewC - S.span / 2 - r.a) / r.s * n;
  for (let x = 0; x < w; x++) {
    const i0 = Math.floor(p0 + x * k + k * 0.5);
    let v = i0 >= 0 && i0 < n ? r.b[i0] : 0;
    if (k > 1.5) for (let i = Math.floor(p0 + x * k), e = Math.min(n, p0 + (x + 1) * k); i < e; i++) if (i >= 0 && r.b[i] > v) v = r.b[i];
    px[off + x] = lut[v];
  }
}

function draw() {
  frame = 0;
  if (!W) return;
  const low = floor - 3 - S.bright, high = low + clamp(peak - floor + 8, 40, 85) * (1.5 - S.contrast / 100);
  if (Math.abs(low - shownLow) > 1.5 || Math.abs(high - shownHigh) > 1.5) { shownLow = low; shownHigh = high; makeLut(); dirty = true; }

  const cv = $("fall"), w = cv.width, h = cv.height, fresh = Math.min(newRows, h);
  if (dirty || fresh > 60) {
    const img = fall.createImageData(w, h), px = new Uint32Array(img.data.buffer).fill(0xff140f0c);
    for (let y = 0; y < Math.min(h, rows.length); y++) paintRow(px, y * w, w, rows[rows.length - 1 - y]);
    fall.putImageData(img, 0, 0);
  } else if (fresh) {
    fall.drawImage(cv, 0, 0, w, h - fresh, 0, fresh, w, h - fresh);
    const img = fall.createImageData(w, fresh), px = new Uint32Array(img.data.buffer);
    for (let y = 0; y < fresh; y++) paintRow(px, y * w, w, rows[rows.length - 1 - y]);
    fall.putImageData(img, 0, 0);
  }
  newRows = 0;
  drawSpectrum();
  if (dirty) drawAxis();
  dirty = false;
}

function drawSpectrum() {
  const H = $("spec").clientHeight, g = spec;
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.fillStyle = "#0c0f14"; g.fillRect(0, 0, W, H);
  const lo = floor - 8, hi = Math.max(floor + 45, peak + 8), y = (db) => H - (db - lo) / (hi - lo) * H;
  g.font = "12px system-ui, sans-serif"; g.textAlign = "left"; g.textBaseline = "middle"; g.lineWidth = 1;
  const every = (hi - lo) / H * 34 > 10 ? 20 : 10;
  for (let db = Math.ceil(lo / every) * every; db < hi - 3; db += every) {
    g.strokeStyle = "#1b222c"; g.beginPath(); g.moveTo(0, y(db)); g.lineTo(W, y(db)); g.stroke();
    g.fillStyle = "#66738a"; g.fillText(db, 6, y(db) - 8);
  }
  const [p1, p2] = passband(), x0 = xOf(S.vfo), xa = xOf(S.vfo + p1), xb = xOf(S.vfo + p2);
  g.fillStyle = "rgba(255,180,84,.16)"; g.fillRect(xa, 0, Math.max(2, xb - xa), H);
  if (trace) {
    const n = trace.b.length, k = trace.s / n;
    g.beginPath();
    let first = null, last = 0;
    for (let i = 0; i < n; i++) {
      const x = xOf(trace.a + (i + 0.5) * k);
      if (x < -5 || x > W + 5 || trace.b[i] < 1) continue;
      const v = y(trace.b[i] / 2 - 120);
      if (first === null) { g.moveTo(x, v); first = x; } else g.lineTo(x, v);
      last = x;
    }
    g.strokeStyle = "#8fd3ff"; g.lineWidth = 1.2; g.stroke();
    if (first !== null) {
      g.lineTo(last, H); g.lineTo(first, H); g.closePath();
      const gr = g.createLinearGradient(0, 0, 0, H);
      gr.addColorStop(0, "rgba(80,160,230,.45)"); gr.addColorStop(1, "rgba(30,70,120,.12)");
      g.fillStyle = gr; g.fill();
    }
  }
  if (S.sqlOn) {
    // Where a signal filling the whole filter would have to reach; `floor` is the drawn noise level.
    const q = y(floor + S.sql);
    g.strokeStyle = sqOpen ? "#57c785" : "#ff6b5e"; g.setLineDash([5, 4]); g.beginPath(); g.moveTo(xa, q); g.lineTo(xb, q); g.stroke(); g.setLineDash([]);
  }
  for (const s of signals) {
    const x = xOf(s.f);
    if (x < -8 || x > W + 8) continue;
    g.fillStyle = s.now ? "#57c785" : "#4a5566";
    g.beginPath(); g.moveTo(x - 6, 0); g.lineTo(x + 6, 0); g.lineTo(x, 10); g.fill();
  }
  g.strokeStyle = "#ff6b5e"; g.lineWidth = 1.5; g.beginPath(); g.moveTo(x0, 0); g.lineTo(x0, H); g.stroke();
  drawTags(g, H);
}

// Names of known channels and of the listener's map, right on the spectrum. Click one to tune in.
let tags = [];  // what is drawn: { x1, x2, y, go }
function drawTags(g, H) {
  tags = [];
  const a = fOf(0), b = fOf(W), all = [...known, ...S.marks.filter((m) => !onMap(m.f))].map((m) => ({ f: m.f, name: m.name, mine: true, col: "#ffb454", go: () => goMark(m) }));
  for (const band of BANDS) {
    if (!band.channels.length || band.hi < a || band.lo > b) continue;
    for (const [tag, f] of band.channels)
      if (!all.some((q) => q.mine && Math.abs(q.f - f) < 100)) all.push({ f, name: tag, col: GROUPS[band.group][1], go: () => goBand(band, f, true) });
  }
  // The station we are on and the listener's map get their place first.
  const rank = (q) => (Math.abs(q.f - S.vfo) < 100 ? 0 : q.mine ? 1 : 2);
  g.font = "12px system-ui, sans-serif"; g.textAlign = "left"; g.textBaseline = "middle"; g.lineWidth = 1;
  const seen = all.filter((t) => t.f >= a && t.f <= b).sort((p, r) => rank(p) - rank(r) || p.f - r.f);
  g.globalAlpha = 0.45; g.setLineDash([2, 4]);
  for (const q of seen) { const x = xOf(q.f); g.strokeStyle = q.col; g.beginPath(); g.moveTo(x, 14); g.lineTo(x, H); g.stroke(); }
  g.globalAlpha = 1; g.setLineDash([]);
  for (const q of seen) q.text = q.name.length > 26 ? q.name.slice(0, 25) + "…" : q.name;
  // Crowded: names like "K7 Kanał miejski" shrink to "K7", except where we are tuned.
  if (seen.reduce((n, q) => n + g.measureText(q.text).width + 15, 0) > W * 1.3)
    for (const q of seen) { const short = q.name.split(" ")[0]; if (rank(q) && short.length <= 4 && /\d/.test(short)) q.text = short; }
  for (const q of seen) {
    const x = xOf(q.f), text = q.text, w = g.measureText(text).width + 12;
    const x1 = clamp(x - w / 2, 2, Math.max(2, W - w - 2));
    const y = [14, 36, 58].find((v) => v + 20 < H / 2 && !tags.some((t) => t.y === v && x1 < t.x2 + 3 && x1 + w > t.x1 - 3));
    if (y === undefined) continue;  // no room: the line stays, zooming in brings the name
    tags.push({ x1, x2: x1 + w, y, go: q.go });
    g.fillStyle = "#161b23"; g.fillRect(x1, y, w, 19);
    g.strokeStyle = q.col; g.strokeRect(x1 + 0.5, y + 0.5, w - 1, 18);
    g.fillStyle = q.col; g.fillText(text, x1 + 6, y + 10);
  }
}
const tagAt = (e) => { const r = $("spec").getBoundingClientRect(), x = e.clientX - r.left, y = e.clientY - r.top; return tags.find((t) => x >= t.x1 && x <= t.x2 && y >= t.y - 1 && y <= t.y + 21); };

function drawAxis() {
  const g = axis, H = 46;
  g.setTransform(dpr, 0, 0, dpr, 0, 0);
  g.fillStyle = "#161b23"; g.fillRect(0, 0, W, H);
  // band strip
  const a = fOf(0), b = fOf(W);
  g.font = "12px system-ui, sans-serif"; g.textBaseline = "middle"; g.textAlign = "left";
  for (const band of [...BANDS].sort((p, q) => (q.hi - q.lo) - (p.hi - p.lo))) {
    if (band.hi < a || band.lo > b) continue;
    const x1 = Math.max(0, xOf(band.lo)), x2 = Math.min(W, xOf(band.hi)), col = GROUPS[band.group][1];
    g.fillStyle = "#161b23"; g.fillRect(x1, 26, x2 - x1, 20);
    g.globalAlpha = 0.28; g.fillStyle = col; g.fillRect(x1, 26, x2 - x1, 20);
    g.globalAlpha = 1; g.fillRect(x1, 26, x2 - x1, 2);
    if (x2 - x1 > 40) {
      g.save(); g.beginPath(); g.rect(x1, 26, x2 - x1 - 4, 20); g.clip();
      g.fillStyle = "#e3e8ef"; g.fillText(band.name, x1 + 6, 37); g.restore();
    }
  }
  // frequency ticks
  const raw = S.span / (W / 95), mag = 10 ** Math.floor(Math.log10(raw)), st = [1, 2, 5, 10].map((k) => k * mag).find((k) => k >= raw);
  const dec = Math.max(1, Math.ceil(6 - Math.log10(st) - 1e-9));
  g.textAlign = "center"; g.strokeStyle = "#4a5566"; g.lineWidth = 1;
  for (let f = Math.ceil(a / st) * st; f < b; f += st) {
    const x = xOf(f);
    g.beginPath(); g.moveTo(x, 0); g.lineTo(x, 5); g.stroke();
    if (x > 24 && x < W - 24) { g.fillStyle = "#b3bdcb"; g.fillText((f / 1e6).toLocaleString("pl-PL", { minimumFractionDigits: dec, maximumFractionDigits: dec }), x, 15); }
  }
  g.strokeStyle = "#ff6b5e"; g.lineWidth = 1.5; g.beginPath(); g.moveTo(xOf(S.vfo), 0); g.lineTo(xOf(S.vfo), 26); g.stroke();
}

// ------------------------------------------------------------------ mouse, touch, keyboard

const view = $("view"), touches = new Map();
let drag = null;
const edgeAt = (x, touch) => {
  const [p1, p2] = passband(), a = xOf(S.vfo + p1), b = xOf(S.vfo + p2), r = touch ? 0 : 6;
  if (b - a < 14 || !r) return 0;
  if (Math.abs(x - b) < r && S.mode !== "LSB") return 1;
  if (Math.abs(x - a) < r && S.mode !== "USB") return -1;
  return 0;
};
const px = (e) => e.clientX - view.getBoundingClientRect().left;

view.addEventListener("pointerdown", (e) => {
  if (e.button || e.target.closest("button")) return;
  touches.set(e.pointerId, px(e));
  view.setPointerCapture(e.pointerId);
  if (touches.size === 2) {
    const [a, b] = [...touches.values()];
    drag = { pinch: Math.max(20, Math.abs(a - b)), span: S.span, f: fOf((a + b) / 2) };
  } else if (touches.size === 1) drag = { x: px(e), c: viewC, edge: edgeAt(px(e), e.pointerType === "touch"), moved: false };
});
view.addEventListener("pointermove", (e) => {
  const x = px(e);
  if (!drag) {
    if (e.pointerType === "touch") return;
    view.style.cursor = tagAt(e) ? "pointer" : edgeAt(x) ? "ew-resize" : "crosshair";
    const hv = $("hover");
    hv.hidden = false; hv.textContent = mhz(fOf(x)) + " MHz";
    hv.style.left = clamp(x + 12, 0, W - hv.offsetWidth - 4) + "px";
    return;
  }
  if (touches.has(e.pointerId)) touches.set(e.pointerId, x);
  if (drag.pinch) {
    if (touches.size === 2) { const [a, b] = [...touches.values()]; setSpan(drag.span * drag.pinch / Math.max(20, Math.abs(a - b)), drag.f); }
    return;
  }
  if (!drag.moved && Math.abs(x - drag.x) < 5) return;
  drag.moved = true;
  if (drag.edge) setBw(S.mode === "USB" || S.mode === "LSB" ? Math.abs(fOf(x) - S.vfo) - 100 : 2 * Math.abs(fOf(x) - S.vfo));
  else { view.style.cursor = "grabbing"; $("hover").hidden = true; pan(drag.c - (x - drag.x) / W * S.span); }
});
const release = (e) => {
  if (!touches.delete(e.pointerId)) return;
  if (drag && !drag.pinch && !drag.moved && e.type === "pointerup") { const t = tagAt(e); if (t) t.go(); else clickTune(fOf(px(e))); }
  if (!touches.size) { drag = null; view.style.cursor = "crosshair"; }
};
view.addEventListener("pointerup", release);
view.addEventListener("pointercancel", release);
view.addEventListener("pointerleave", () => { $("hover").hidden = true; });

function clickTune(f) {
  setFreq(snap(f));
  if (S.magnet) autotune(f, Math.max(S.bw / 2, S.span / W * 8));
}

// One notch of a wheel is one step; trackpads send many tiny events, so add them up.
let wheelSum = 0, wheelAt = 0;
function wheelSteps(e) {
  e.preventDefault();
  const now = performance.now(), d = (Math.abs(e.deltaY) > Math.abs(e.deltaX) ? e.deltaY : -e.deltaX) * (e.deltaMode === 1 ? 33 : 1);
  if (now - wheelAt > 300 || d * wheelSum < 0) wheelSum = 0;
  wheelAt = now;
  if (Math.abs(d) >= 80) { wheelSum = 0; return -Math.sign(d); }
  wheelSum += d;
  const n = Math.trunc(wheelSum / 40);
  wheelSum -= n * 40;
  return -n;
}
view.addEventListener("wheel", (e) => {
  const x = px(e);
  if (e.ctrlKey || e.shiftKey || e.metaKey) {
    e.preventDefault();
    setSpan(S.span * Math.exp(clamp(e.deltaY || e.deltaX, -80, 80) * 0.006), fOf(x));
  } else { const n = wheelSteps(e); if (n) stepBy(n); }
}, { passive: false });

document.addEventListener("keydown", (e) => {
  if (e.target.closest("input:not([type=range]):not([type=checkbox]), select, dialog") || e.ctrlKey || e.metaKey || e.altKey) return;
  const onRange = e.target.matches("input[type=range], #meter");
  if (/^[0-9]$/.test(e.key)) { e.preventDefault(); openEntry(e.key); }
  else if (e.key === "ArrowRight" && !onRange) stepBy(e.shiftKey ? 10 : 1);
  else if (e.key === "ArrowLeft" && !onRange) stepBy(e.shiftKey ? -10 : -1);
  else if (e.key === "ArrowUp" && !onRange) { e.preventDefault(); setSpan(S.span / 1.5); }
  else if (e.key === "ArrowDown" && !onRange) { e.preventDefault(); setSpan(S.span * 1.5); }
  else if (e.key === " " && !e.target.matches("button, summary, input")) { e.preventDefault(); playing ? stop() : start(); }
  else if (e.key === "m") $("mute").click();
  else if (e.key === "d") $("tune").click();
  else if (e.key === "b" && playing) goBack(10);
  else if (e.key === "p" && playing) hold();
  else if (e.key === ".") seek(1);
  else if (e.key === ",") seek(-1);
});

// ------------------------------------------------------------------ frequency display

const digits = [];
for (let i = 9; i >= 0; i--) {
  const el = document.createElement("span"), unit = 10 ** i;
  el.addEventListener("wheel", (e) => { const n = wheelSteps(e); if (n) setFreq(S.vfo + n * unit); }, { passive: false });
  el.addEventListener("click", (e) => {
    const r = el.getBoundingClientRect();
    setFreq(S.vfo + (e.clientY < r.top + r.height / 2 ? unit : -unit));
  });
  $("freq").append(el);
  digits.push(el);
  if (i && i % 3 === 0) { const dot = document.createElement("i"); dot.textContent = "."; $("freq").append(dot); }
}
function showFreq() {
  const s = String(S.vfo).padStart(10, "0"), lead = s.search(/[1-9]/);
  digits.forEach((el, i) => { el.textContent = s[i]; el.className = i < lead ? "z" : ""; });
  document.title = mhz(S.vfo) + " MHz · MetroSDR";
  nowPlaying();
  markActive();
}

// 97,5 -> MHz; 7100 -> kHz; 446068750 -> Hz. Units can also be typed: "7100k", "145.5M".
function parseFreq(t) {
  const m = /^([\d\s.,]+?)\s*(hz|khz|k|mhz|m)?$/i.exec(t.trim());
  if (!m) return NaN;
  let s = m[1].replace(/\s/g, "").replace(/,/g, ".");
  const parts = s.split(".");
  if (parts.length > 2) s = parts.join("");  // 446.068.750 = thousands separators
  const v = parseFloat(s), u = (m[2] || "")[0]?.toLowerCase();
  if (u === "m") return v * 1e6;
  if (u === "k") return v * 1e3;
  if (u === "h") return v;
  return v < 1800 ? v * 1e6 : v < 1800000 ? v * 1e3 : v;
}
function openEntry(first = "") {
  $("freq").hidden = true; $("freqform").hidden = false;
  const i = $("freqinput");
  i.value = first; i.placeholder = mhz(S.vfo); i.focus();
  hintEntry();
}
function closeEntry() { $("freq").hidden = false; $("freqform").hidden = true; }
function hintEntry() {
  const f = parseFreq($("freqinput").value), ok = f >= FMIN && f <= FMAX;
  $("freqhint").textContent = !$("freqinput").value ? "np. 97,5 albo 446,06875 (MHz)" : ok ? `= ${mhz(f)} MHz, Enter` : "Zakres: 0,5 do 1766 MHz";
  return ok ? f : NaN;
}
$("freqinput").addEventListener("input", hintEntry);
$("freqinput").addEventListener("blur", closeEntry);
$("freqinput").addEventListener("keydown", (e) => { if (e.key === "Escape") closeEntry(); });
$("freqform").addEventListener("submit", (e) => { e.preventDefault(); const f = hintEntry(); if (f) { setFreq(f); closeEntry(); } });
$("typefreq").addEventListener("mousedown", (e) => e.preventDefault());
$("typefreq").addEventListener("click", () => ($("freqform").hidden ? openEntry() : closeEntry()));

// ------------------------------------------------------------------ panel

for (const m of Object.keys(MODES)) {
  const b = document.createElement("button");
  b.textContent = m; b.dataset.m = m;
  b.title = { WFM: "Radio FM", NFM: "Krótkofalówki, służby", AM: "Lotnictwo, CB, fale średnie", USB: "Krótkofalowcy powyżej 10 MHz", LSB: "Krótkofalowcy poniżej 10 MHz", CW: "Telegrafia", DSB: "Dwuwstęgowa" }[m];
  b.onclick = () => setMode(m);
  $("modes").append(b);
}
for (const s of STEPS) $("step").append(new Option(s >= 1e6 ? "1 MHz" : width(s), s));

function showMode() {
  for (const b of $("modes").children) b.setAttribute("aria-pressed", b.dataset.m === S.mode);
  const d = MODES[S.mode], r = $("bw");
  r.min = d[0]; r.max = d[1]; r.step = d[3]; r.value = S.bw;
  $("bwout").textContent = width(S.bw);
  $("step").value = S.step;
  $("stereorow").hidden = S.mode !== "WFM";
  showClean();
}
function showBand() {
  const b = bandAt(S.vfo);
  const c = b && b.channels.find(([, f]) => Math.abs(f - S.vfo) < 100);
  $("bandname").textContent = b ? (c ? `${b.name}: ${c[0]}` : b.name) + (b.mode ? "" : " (cyfrowe, bez odsłuchu)") : "";
  const m = onMap(S.vfo);
  if (m) $("bandname").textContent = m.group ? `${m.group}: ${m.name}` : m.name;
  $("bandname").title = m ? m.note : "";
}
function showGain() {
  const auto = gain < 0;
  $("gainauto").checked = auto;
  $("gain").disabled = auto;
  $("gain").max = Math.max(1, gains.length - 1);
  if (!auto) $("gain").value = Math.max(0, gains.indexOf(gain));
  const now = auto ? autoGain : gain;
  if (auto && gains.length) $("gain").value = Math.max(0, gains.indexOf(autoGain));
  $("gainout").textContent = auto && !autoGain ? "auto" : (now / 10).toLocaleString("pl-PL") + " dB";
}
const METER_MAX = 70;
function showMeter() {
  const pct = (db) => clamp(db / METER_MAX * 100, 0, 100) + "%";
  $("meterfill").style.width = pct(level);
  $("metersql").hidden = !S.sqlOn;
  $("metersql").style.left = pct(S.sql);
  $("snr").textContent = playing ? `Sygnał ${Math.max(0, Math.round(level))} dB nad szumem` : "Sygnał";
  $("flags").textContent = !playing ? "" : outBand ? "Poza pasmem" : clipping && gain >= 0 ? "Przesterowany" : S.sqlOn && !sqOpen ? "Wyciszony" : isStereo && S.stereo ? "Stereo" : S.mode === "NFM" && digi && digi.kind && Math.abs(digi.f - S.vfo) < 1500 ? digi.kind : S.mode === "NFM" && ctcss && ctcss.hz && Math.abs(ctcss.f - S.vfo) < 1500 ? `Ton ${ctcss.hz.toLocaleString("pl-PL", { minimumFractionDigits: 1 })}` : S.mode === "NFM" && ctcss && ctcss.dcs && Math.abs(ctcss.f - S.vfo) < 1500 ? `DCS ${ctcss.dcs}` : "";
  $("flags").title = S.mode !== "NFM" ? "" : digi && digi.kind ? "Transmisja cyfrowa: nie da się jej tu odsłuchać" : "Ton CTCSS (Hz) lub kod DCS, po którym radia rozpoznają swoją grupę";
  $("flags").style.color = outBand || (clipping && gain >= 0) || (S.sqlOn && !sqOpen) ? "var(--red)" : "";
}
function setSql(v, on = true) {
  S.sql = clamp(Math.round(v), 0, 40); S.sqlOn = on;
  $("sql").value = S.sql; $("sqlon").checked = on; $("sqlout").textContent = on ? S.sql + " dB" : "wył.";
  sendSoon("sql", "sql " + (on ? S.sql : -1));
  showMeter(); drawAll(); save();
}

$("play").onclick = () => (playing ? stop() : start());
$("big").onclick = start;
$("volume").oninput = (e) => { S.volume = +e.target.value; S.muted = false; setVolume(); };
$("mute").onclick = () => { S.muted = !S.muted; setVolume(); };
$("menu").onclick = () => document.body.classList.toggle("open");
view.addEventListener("pointerdown", () => document.body.classList.remove("open"));
$("automode").onchange = (e) => { S.auto = e.target.checked; if (S.auto) applyBand(true); save(); };
$("bw").oninput = (e) => setBw(+e.target.value);
$("step").onchange = (e) => { S.step = +e.target.value; e.target.blur(); save(); };
$("magnet").onchange = (e) => { S.magnet = e.target.checked; save(); };
$("prev").onclick = () => seek(-1);
$("next").onclick = () => seek(1);
$("tune").onclick = () => autotune(S.vfo, TUNE_RANGE[S.mode], true);
$("scan").onclick = () => {
  if (scanning) return send("scan 0");
  if (listeners > 1 && !confirm("Przeszukiwanie na chwilę przerwie dźwięk wszystkim słuchaczom. Zacząć?")) return;
  send("scan 1");
};
$("tone").oninput = (e) => { S.tone = +e.target.value; showClean(); sendSoon("clean", cleanCmd()); save(); };
$("nr").oninput = (e) => { S.nr = +e.target.value; showClean(); sendSoon("clean", cleanCmd()); save(); };
for (const k of ["notch", "blank", "voice"]) $(k).onchange = (e) => { S[k] = e.target.checked; sendClean(); save(); };
for (const b of $("cleanmodes").children) b.onclick = () => { S.clean = b.dataset.c; if (S.clean === "manual" && !S.nr && !S.notch && !S.blank && !S.voice) S.nr = 40; sendClean(); showClean(); save(); };
$("fine").onchange = (e) => { S.fine = e.target.checked; sendClean(); save(); };
$("stereo").onchange = (e) => { S.stereo = e.target.checked; send("stereo " + (S.stereo ? 1 : 0)); showMeter(); save(); };
$("sql").oninput = (e) => setSql(+e.target.value);
$("sqlon").onchange = (e) => setSql(S.sql, e.target.checked);
$("gainauto").onchange = (e) => send("gain " + (e.target.checked ? -1 : gains[+$("gain").value] ?? 402));
$("gain").oninput = (e) => { gain = gains[+e.target.value]; showGain(); sendSoon("gain", "gain " + gain, 80); };
$("zoom").oninput = (e) => setSpan(rate * (12000 / rate) ** (e.target.value / 100));
$("contrast").oninput = (e) => { S.contrast = +e.target.value; drawAll(); save(); };
$("bright").oninput = (e) => { S.bright = +e.target.value; drawAll(); save(); };
$("idle").onchange = (e) => { S.idle = +e.target.value; save(); };
$("speed").onchange = (e) => { S.speed = +e.target.value; sendView(); save(); };

const meterSet = (e) => { const r = $("meter").getBoundingClientRect(); setSql((e.clientX - r.left) / r.width * METER_MAX); };
$("meter").addEventListener("pointerdown", (e) => { $("meter").setPointerCapture(e.pointerId); meterSet(e); });
$("meter").addEventListener("pointermove", (e) => { if (e.buttons) meterSet(e); });
$("meter").addEventListener("keydown", (e) => { const d = { ArrowLeft: -1, ArrowRight: 1 }[e.key]; if (d) setSql(S.sql + d); });

const entries = [];  // [element, frequency]
function item(name, f, color, go, stay) {
  const b = document.createElement("button"), sp = document.createElement("span"), sm = document.createElement("small");
  b.className = "item";
  if (color) { const em = document.createElement("em"); em.style.background = color; b.append(em); }
  sp.textContent = name; sm.textContent = mhz(f);
  b.append(sp, sm);
  b.onclick = () => { go(); if (!stay) document.body.classList.remove("open"); b.blur(); };
  return b;
}
for (const [key, [name, color]] of Object.entries(GROUPS)) {
  if (key === "x") continue;
  const d = document.createElement("details"), sum = document.createElement("summary"), list = document.createElement("div");
  sum.textContent = name; list.className = "list";
  for (const b of BANDS.filter((q) => q.group === key)) {
    const row = document.createElement("div");
    row.className = "band";
    row.append(item(b.name, b.go, color, () => goBand(b), true));  // stay open: the list of signals is what you came for
    list.append(row);
    if (!b.channels.length) continue;
    const sub = document.createElement("div"), more = document.createElement("button");
    sub.className = "channels"; sub.hidden = true;
    more.className = "more"; more.title = "Kanały";
    more.setAttribute("aria-label", "Kanały: " + b.name); more.setAttribute("aria-expanded", "false");
    more.onclick = () => { sub.hidden = !sub.hidden; more.setAttribute("aria-expanded", String(!sub.hidden)); };
    for (const [n, f, , about] of b.channels) { const el = item(n, f, null, () => goBand(b, f)); el.title = about; entries.push([el, f]); sub.append(el); }
    row.append(more);
    list.append(sub);
  }
  d.append(sum, list);
  $("bands").append(d);
}
function markActive() {
  for (const [el, f] of entries) el.classList.toggle("on", f === S.vfo);
  for (const el of document.querySelectorAll("#marks li, .mapitem")) el.firstChild.classList.toggle("on", Math.abs(el.dataset.f - S.vfo) < 100);
  $("mapadd").textContent = onMap(S.vfo) ? "Edytuj bieżącą" : "Zapisz bieżącą";
}
function goMark(m) { lastBand = bandAt(m.f); setMode(m.mode, m.bw, m.step); setFreq(m.f, true); showBand(); }
function showMarks() {  // bookmarks from before the map, kept in this browser only
  $("oldmarks").hidden = !S.marks.length;
  $("marks").replaceChildren(...S.marks.map((m) => {
    const li = document.createElement("li");
    li.dataset.f = m.f;
    li.append(item(m.name, m.f, "#ffb454", () => goMark(m)));
    return li;
  }));
  markActive();
}

// ------------------------------------------------------------------ the map: our own list of who is where, shared by all listeners

let known = [], editing = null;
const openGroups = new Set();
const today = () => { const d = new Date(); return `${d.getFullYear()}-${String(d.getMonth() + 1).padStart(2, "0")}-${String(d.getDate()).padStart(2, "0")}`; };
const day = (s) => s.split("-").reverse().join(".");
// The entry at this frequency; a received signal is measured less exactly than a typed number.
const onMap = (f, by = 100) => known.reduce((best, m) => (Math.abs(m.f - f) <= Math.min(Math.abs((best?.f ?? Infinity) - f), by) ? m : best), null);

async function mapCall(body) {
  const r = await fetch("map", body ? { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) } : { cache: "no-store" });
  const d = r.ok && (r.headers.get("Content-Type") || "").includes("json") ? await r.json() : null;
  if (!d) throw new Error(r.status);
  known = d.items;
  showMap(); showBand(); showSignals(); drawAll();
}
const loadMap = () => mapCall().catch(() => { if (!known.length) $("maphint").textContent = "Nie udało się wczytać mapy."; });

function showMap() {
  const q = $("mapfind").value.trim().toLowerCase().replace(",", "."), groups = new Map();
  const hits = known.filter((m) => !q || `${m.name} ${m.group} ${m.note} ${(m.f / 1e6).toFixed(6)}`.toLowerCase().includes(q));
  for (const m of hits) { const g = m.group || "Inne"; groups.has(g) ? groups.get(g).push(m) : groups.set(g, [m]); }
  $("map").replaceChildren(...[...groups].sort((a, b) => a[0].localeCompare(b[0], "pl")).map(([name, list]) => {
    const d = document.createElement("details"), sum = document.createElement("summary"), n = document.createElement("small"), box = document.createElement("div");
    n.textContent = list.length; sum.append(name, " ", n); box.className = "list";
    if (list.some((m) => m.mode === "NFM" || m.mode === "AM")) {
      const go = document.createElement("button");
      go.className = "link scango"; go.textContent = "Skanuj"; go.title = `Krąż po kanałach „${name}” i zatrzymuj się tam, gdzie ktoś mówi`;
      go.onclick = (e) => { e.preventDefault(); startLive(name, list); };
      sum.append(go);
    }
    d.open = !!q || openGroups.has(name);
    d.ontoggle = () => { if (!$("mapfind").value.trim()) d.open ? openGroups.add(name) : openGroups.delete(name); };
    for (const m of list) {
      const row = document.createElement("div"), ed = document.createElement("button"), go = item(m.name, m.f, "#ffb454", () => goMark(m));
      row.className = "mapitem"; row.dataset.f = m.f;
      go.title = [m.note, m.heard && `Ostatnio słyszane: ${day(m.heard)}`].filter(Boolean).join("\n");
      ed.className = "icon edit"; ed.textContent = "✎"; ed.title = "Edytuj"; ed.setAttribute("aria-label", "Edytuj " + m.name);
      ed.onclick = () => editMap(m);
      row.append(go, ed); box.append(row);
    }
    d.append(sum, box);
    return d;
  }));
  $("maphint").textContent = !known.length ? "Mapa jest pusta. Dostrój się do czegoś i zapisz." : hits.length ? "" : "Nic takiego nie ma na mapie.";
  $("mapgroups").replaceChildren(...[...new Set(known.map((m) => m.group).filter(Boolean))].map((g) => new Option(g)));
  markActive();
}
function editMap(m, fresh) {   // fresh: a suggestion, not on the map yet
  const b = bandAt(S.vfo), c = b && b.channels.find(([, f]) => Math.abs(f - S.vfo) < 100);
  editing = m || { f: S.vfo, name: c ? c[0] : "", group: b ? b.name : "", note: "", mode: S.mode, bw: S.bw, step: S.step, heard: "" };
  if (fresh) m = null;
  $("maptitle").textContent = m ? "Wpis na mapie" : "Nowy wpis na mapie";
  $("mapname").value = editing.name; $("mapfreq").value = mhz(editing.f).replace(/\s/g, ""); $("mapmode").value = editing.mode;
  $("mapgroup").value = editing.group; $("mapnote").value = editing.note; $("mapheard").checked = !m;
  $("mapheardtext").textContent = "Słyszane dzisiaj" + (editing.heard ? ` (ostatnio ${day(editing.heard)})` : "");
  $("mapdel").hidden = !m; $("maperr").textContent = "";
  $("mapdlg").showModal();
  if (!m) $("mapname").focus();
}
async function mapDo(body, done) {
  $("mapsave").disabled = $("mapdel").disabled = true;
  try { await mapCall(body); $("mapdlg").close(); toast(done); }
  catch { $("maperr").textContent = "Nie udało się zapisać. Sprawdź połączenie i spróbuj jeszcze raz."; }
  $("mapsave").disabled = $("mapdel").disabled = false;
}
$("mapform").onsubmit = (e) => {
  e.preventDefault();
  const text = $("mapfreq").value.replace(/\s/g, "").replace(",", "."), f = /^\d+(\.\d+)?$/.test(text) ? Math.round(text * 1e6) : 0, mode = $("mapmode").value, name = $("mapname").value.trim();
  if (!name) { $("maperr").textContent = "Wpisz nazwę."; return; }
  if (f < FMIN || f > FMAX) { $("maperr").textContent = "Podaj częstotliwość od 0,5 do 1766 MHz."; return; }
  const own = mode === editing.mode ? {} : { bw: MODES[mode][2], step: MODES[mode][4] };
  const m = { ...editing, ...own, f, name, mode, group: $("mapgroup").value.trim(), note: $("mapnote").value.trim(), heard: $("mapheard").checked ? today() : editing.heard };
  if (m.group) openGroups.add(m.group); else openGroups.add("Inne");
  mapDo({ op: "put", item: m }, "Zapisano na mapie");
};
$("mapdel").onclick = () => { if (confirm(`Usunąć „${editing.name}” z mapy? Zniknie u wszystkich.`)) mapDo({ op: "del", id: editing.id }, "Usunięto z mapy"); };
$("mapcancel").onclick = () => $("mapdlg").close();
$("mapadd").onclick = () => editMap(onMap(S.vfo));
$("mapfind").oninput = showMap;
$("mapload").onclick = () => $("mapfile").click();
$("mapfile").onchange = async () => {   // somebody else's map: only what we do not have yet is added
  const file = $("mapfile").files[0];
  $("mapfile").value = "";
  if (!file) return;
  let items;
  try { const d = JSON.parse(await file.text()); items = Array.isArray(d) ? d : d.items; } catch { /* told below */ }
  if (!Array.isArray(items) || !items.length) return toast("To nie jest plik mapy (JSON).");
  if (!confirm(`Wpisów w pliku: ${items.length}. Dodać te, których tu nie ma? Obecne wpisy zostaną bez zmian.`)) return;
  const before = known.length;
  try { await mapCall({ op: "import", items }); toast(`Dodano do mapy: ${known.length - before}`); }
  catch { toast("Nie udało się wczytać pliku. Sprawdź, czy to mapa z tego programu."); }
};
$("mapmode").append(...Object.keys(MODES).map((m) => new Option(m)));
$("movemarks").onclick = async () => {
  $("movemarks").disabled = true;
  try {
    while (S.marks.length) {
      const m = S.marks[0];
      if (!onMap(m.f)) await mapCall({ op: "put", item: { ...m, group: "Zakładki", note: "", heard: "" } });
      S.marks.shift(); save();
    }
    openGroups.add("Zakładki"); showMap(); toast("Zakładki są na mapie");
  } catch { toast("Nie udało się przenieść wszystkich zakładek."); }
  $("movemarks").disabled = false; showMarks(); drawAll();
};
document.addEventListener("visibilitychange", () => { if (!document.hidden) { loadMap(); loadRecs(); } });

setInterval(() => {
  $("traffic").textContent = online ? `Łącze: ${(bytes * 8 / 2e6).toLocaleString("pl-PL", { maximumFractionDigits: 2 })} Mbit/s` : "Rozłączono";
  bytes = 0;
}, 2000);

// ------------------------------------------------------------------ recordings made by the scanner while nobody listens

let recData = null, recShown = 25, recOpen = null, recChan = null;   // recChan: the channel (chanKey) whose recordings are unfolded
let recSeen = S.recSeen || 0;   // everything newer was not there when this list was last opened
const recBox = document.createElement("div"), recAudio = document.createElement("audio");
recBox.className = "recbox"; recAudio.controls = true; recAudio.preload = "none";
recAudio.onplay = () => { if (playing) stop(); };  // not two sounds at once
recAudio.onended = () => {
  const l = recList().filter((i) => recSort() !== "chan" || chanKey(i) === recChan), n = l.findIndex((i) => i.id === recOpen);
  const next = n < 0 ? null : recSort() === "long" ? l[n + 1] : l[n - 1];  // by time the newest is on top, a listener follows time
  if (S.recChain && next) { recShown = Math.max(recShown, n + 2); openRec(next); }
};
recAudio.onerror = () => { if (recOpen) toast("Nie udało się odtworzyć nagrania."); };
const mins = (s) => `${Math.floor(Math.round(s) / 60)}:${String(Math.round(s) % 60).padStart(2, "0")}`;
const recBtn = (text, go) => { const b = document.createElement("button"); b.className = "link"; b.textContent = text; b.onclick = go; return b; };

async function recCall(body) {
  const r = await fetch("rec", body ? { method: "POST", headers: { "Content-Type": "application/json" }, body: JSON.stringify(body) } : { cache: "no-store" });
  const d = r.ok && (r.headers.get("Content-Type") || "").includes("json") ? await r.json() : null;
  if (!d) throw new Error(r.status);
  recData = d;
  showRecs();
}
const recDo = (body) => recCall(body).catch(() => { toast("Nie udało się zapisać zmiany."); if (recData) showRecs(); });
const loadRecs = () => recCall().catch(() => { $("recstate").textContent = "Nie udało się wczytać nagrań."; });

const recFile = (i) => `rec/${i.id}.${i.kind === "obraz" ? "png" : "opus"}`;
function closeRec() { recOpen = null; recAudio.pause(); recAudio.removeAttribute("src"); recBox.remove(); }
function openRec(i) {
  if (recOpen === i.id) { closeRec(); return showRecs(); }
  recOpen = i.id;
  if (i.kind === "obraz") { recAudio.pause(); recAudio.removeAttribute("src"); return showRecs(); }
  recAudio.src = recFile(i);
  showRecs();
  recAudio.play().catch(() => {});
}
const SCRAP = 3;   // s: shorter ones are mostly a single "yes" or a click of the squelch
const chanKey = (i) => `${i.f} ${i.group || "Inne"}`;
// A search looks through all channels at once, so its results come as one list.
const recSort = () => $("recsort").value === "chan" && $("recfind").value.trim() ? "new" : $("recsort").value;
const isScrap = (i) => i.secs < SCRAP && !i.keep && i.kind === "mowa";
const recCount = (n) => `${n} ${n === 1 ? "nagranie" : n % 10 > 1 && n % 10 < 5 && (n % 100 < 12 || n % 100 > 14) ? "nagrania" : "nagrań"}`;
const recWhen = (t) => (t.toDateString() === new Date().toDateString() ? "" : t.toLocaleDateString("pl-PL", { day: "numeric", month: "short" }) + " ") + t.toLocaleTimeString("pl-PL", { hour: "2-digit", minute: "2-digit" });
function recList(scraps = S.recScraps) {
  const l = recPick().filter((i) => scraps || !isScrap(i));
  return recSort() === "long" ? l.sort((a, b) => b.secs - a.secs) : l;
}
function recPick() {
  const w = $("recfind").value.trim().toLowerCase(), k = $("recfilter").value;
  return recData.items.filter((i) => (k === "data" ? i.kind === "inne" : k === "kept" ? i.keep : i.kind !== "inne" && (!k || k === "g:" + (i.group || "Inne")))
    && (!w || `${i.name} ${i.group} ${mhz(i.f)} ${i.text || ""}`.toLowerCase().includes(w)));
}
// Signals the scanner heard off the map, more than once.
function showFinds() {
  const list = (recData.finds || []).filter((i) => !i.steady), steady = (recData.finds || []).length - list.length, off = (recData.groups.find((g) => g.name === "Spoza mapy") || {}).on === false;
  $("recfinds").hidden = !list.length;
  $("findn").textContent = list.length;
  $("finds").replaceChildren(...list.map((i) => {
    const row = document.createElement("div"), go = document.createElement("button"), a = document.createElement("span"), b = document.createElement("small");
    const am = i.f > 118e6 && i.f < 137e6, m = { f: i.f, mode: am ? "AM" : "NFM", bw: am ? 6000 : 12500, step: am ? 8333 : 12500, name: "", group: "", note: "", heard: today() }, t = new Date(i.last * 1000);
    row.className = "mapitem"; go.className = "item rec"; go.title = `Dostrój radio. Siła do ${i.db} dB nad szumem.`;
    a.textContent = (i.f / 1e6).toLocaleString("pl-PL", { minimumFractionDigits: 3, maximumFractionDigits: i.f % 12500 ? 3 : 4 }) + " MHz";
    b.textContent = `${i.n}×, ${t.toDateString() === new Date().toDateString() ? "" : t.toLocaleDateString("pl-PL", { day: "numeric", month: "short" }) + " "}${t.toLocaleTimeString("pl-PL", { hour: "2-digit", minute: "2-digit" })}`;
    go.append(a, b); go.onclick = () => { goMark(m); $("recdlg").close(); };
    row.append(go, recBtn("Na mapę", () => editMap(m, true)), recBtn("Ukryj", () => recDo({ op: "hide", f: i.f })));
    return row;
  }));
  $("findhint").textContent = `Skaner złapał je w pobliżu kanałów z mapy, ale nie ma ich na niej.${off ? "" : " Rozmowy nagrywa jako „Nieznany”."}${steady ? ` Pominięte sygnały ciągłe: ${steady}.` : ""}`;
}
// Which channel talks at what time of day: seconds of speech per hour of listening, over the last two weeks.
function showStats() {
  const box = $("recgrid"), since = Date.now() / 1000 - 14 * 86400, heard = Array(24).fill(0), by = new Map();
  for (const [h, m] of Object.entries(recData.watch || {})) if (new Date(h.replace(" ", "T") + ":00") / 1000 > since) heard[+h.slice(11)] += m;
  for (const i of recData.items) {
    if (i.t < since || i.kind !== "mowa") continue;
    if (!by.has(i.name)) by.set(i.name, { name: i.name, key: chanKey(i), all: 0, n: 0, h: Array(24).fill(0) });
    const c = by.get(i.name);
    c.h[new Date(i.t * 1000).getHours()] += i.secs; c.all += i.secs; c.n++;
  }
  const list = [...by.values()].sort((a, b) => b.all - a.all).slice(0, 15), cells = [];
  const add = (text, cls, title) => { const e = document.createElement("span"); e.textContent = text; if (cls) e.className = cls; if (title) e.title = title; cells.push(e); return e; };
  add("");
  for (let h = 0; h < 24; h++) add(h % 6 ? "" : h, "h");
  for (const c of list) {
    const b = document.createElement("button");
    b.className = "link"; b.textContent = c.name; b.title = `${c.name}: ${c.n} nagrań, razem ${mins(c.all)}`;
    b.onclick = () => { $("recfind").value = $("recfind").value === c.name ? "" : c.name; $("recfilter").value = ""; recShown = 25; recChan = $("recfind").value ? c.key : null; showRecs(); };
    cells.push(b);
    for (let h = 0; h < 24; h++) {
      const e = add("", heard[h] || c.h[h] ? "c" : "c no", `${c.name}, ${h}:00–${h + 1}:00: ` + (c.h[h] ? mins(c.h[h]) : heard[h] ? "cisza" : "skaner wtedy nie działał"));
      if (c.h[h]) e.style.background = `rgba(255, 180, 84, ${clamp(0.3 + 0.7 * Math.sqrt(c.h[h] / Math.max(heard[h], 10) / 6), 0.3, 1).toFixed(2)})`;
    }
  }
  box.replaceChildren(...cells);
  $("recstats").hidden = !list.length;
  const hours = heard.reduce((a, b) => a + b, 0) / 60;
  $("recgridhint").textContent = `Godziny doby, ostatnie dwa tygodnie. Im jaśniej, tym więcej rozmów. Skaner słuchał przez ${hours < 1 ? "mniej niż godzinę" : Math.round(hours) + " godz."}, ciemne pola to godziny, w których nie działał.`;
}
// Which short-wave bands carry, hour by hour: signals counted by the scanner between its rounds.
const CARRY = [["80 m", 3.7e6], ["75 m", 3.95e6], ["60 m", 4.9e6], ["49 m", 6.07e6], ["40 m", 7.1e6], ["41 m", 7.3e6], ["31 m", 9.6e6], ["30 m", 10.12e6], ["25 m", 11.8e6], ["22 m", 13.7e6], ["20 m", 14.2e6], ["19 m", 15.2e6], ["16 m", 17.7e6], ["17 m", 18.13e6], ["15 m", 21.25e6], ["13 m", 21.6e6], ["11 m (CB)", 27.1e6], ["10 m", 28.4e6]];
function showCarry() {
  const log = recData.bands || {}, now = new Date(), hours = [], p = (v) => String(v).padStart(2, "0"), cells = [];
  for (let k = 23; k >= 0; k--) { const t = new Date(now - k * 3600e3); hours.push([t.getHours(), log[`${t.getFullYear()}-${p(t.getMonth() + 1)}-${p(t.getDate())} ${p(t.getHours())}`]]); }
  const newest = hours.findLast(([, v]) => v);
  $("carry").hidden = !newest;
  if (!newest) return;
  cells.push(document.createElement("span"));
  for (const [h] of hours) { const e = document.createElement("span"); e.className = "h"; e.textContent = h % 6 ? "" : h; cells.push(e); }
  for (const [name, f] of CARRY) {
    const go = document.createElement("button"), b = bandAt(f);
    go.className = "link"; go.textContent = name;
    go.onclick = () => { if (b) goBand(b); };
    cells.push(go);
    for (const [h, v] of hours) {
      const e = document.createElement("span"), q = v && v[name], n = q ? q[1] / q[0] : 0;
      e.className = q ? "c" : "c no"; e.title = `${name}, ${h}:00: ` + (q ? `sygnałów ${Math.round(n)}${n ? `, najsilniejszy ${q[2]} dB nad szumem` : ""}` : "bez pomiaru");
      if (n >= 1) e.style.background = `rgba(255, 180, 84, ${clamp(0.12 + Math.sqrt(n / 16) * 0.88, 0, 1).toFixed(2)})`;
      cells.push(e);
    }
  }
  $("carrygrid").replaceChildren(...cells);
  const best = CARRY.map(([name]) => { const q = newest[1][name]; return [name, q ? q[1] / q[0] : 0]; }).filter(([, n]) => n >= 4).sort((a, b) => b[1] - a[1]).slice(0, 3).map(([n]) => n);
  $("carrynow").textContent = best.length ? `Najwięcej sygnałów o ${newest[0]}:00: ${best.join(", ")}.` : `O ${newest[0]}:00 prawie nic nie było słychać.`;
}
// Recordings at a set time, of what is tuned in now.
const localTime = (t) => new Date(t - t.getTimezoneOffset() * 60000).toISOString().slice(0, 16);
function showTimers() {
  const list = recData.timers || [], m = onMap(S.vfo);
  $("timern").textContent = list.length || "";
  $("timerwhat").textContent = `To, co jest teraz nastawione: ${m ? m.name + ", " : ""}${mhz(S.vfo)} MHz ${S.mode}`;
  $("timers").replaceChildren(...list.map((t) => {
    const row = document.createElement("div"), a = document.createElement("span"), d = new Date(t.from * 1000);
    row.className = "mapitem"; a.className = "timer";
    a.textContent = `${t.running ? "Nagrywa teraz" : t.daily ? "Codziennie " + d.toLocaleTimeString("pl-PL", { hour: "2-digit", minute: "2-digit" }) : d.toLocaleString("pl-PL", { weekday: "short", day: "numeric", month: "short", hour: "2-digit", minute: "2-digit" })}, ${Math.round(t.secs / 60)} min: ${t.name ? t.name + ", " : ""}${mhz(t.f)} MHz`;
    row.append(a, recBtn("Usuń", () => recDo({ op: "untimer", id: t.id })));
    return row;
  }));
}
$("timerbox").ontoggle = () => { if ($("timerbox").open) { const t = new Date(Date.now() + 3600e3); t.setMinutes(0, 0, 0); $("timerfrom").value = localTime(t); } };
$("timerform").onsubmit = async (e) => {
  e.preventDefault();
  const from = new Date($("timerfrom").value) / 1000, secs = +$("timersecs").value, m = onMap(S.vfo);
  if (!(from + secs > Date.now() / 1000)) { $("timerhint").textContent = "Ta godzina już minęła. Wybierz późniejszą."; return; }
  try {
    await recCall({ op: "timer", f: Math.round(S.vfo), mode: S.mode, bw: S.bw, step: S.step, name: m ? m.name.slice(0, 60) : "", from: Math.round(from), secs, daily: $("timerdaily").checked });
    $("timerhint").textContent = "Nastawione. Nagranie pojawi się na liście, w grupie „Nastawione”.";
  } catch { $("timerhint").textContent = "Nie udało się nastawić. Sprawdź datę (najdalej 40 dni naprzód) i spróbuj jeszcze raz."; }
};
// The beginning of the text, or the place where the searched word is.
function saidPart(text) {
  const w = $("recfind").value.trim().toLowerCase(), k = w ? text.toLowerCase().indexOf(w) : -1;
  return k > 30 ? "…" + text.slice(text.indexOf(" ", k - 25) + 1) : text;
}
// The recordings themselves, with a heading for every day.
function recRows(list) {
  const out = [];
  let date = "";
  for (const i of list.slice(0, recShown)) {
    const t = new Date(i.t * 1000), dd = t.toLocaleDateString("pl-PL", { weekday: "long", day: "numeric", month: "long" });
    if (dd !== date && recSort() !== "long") { const h = document.createElement("h3"); h.textContent = date = dd; out.push(h); }
    const row = document.createElement("div"), go = document.createElement("button"), name = document.createElement("span"), len = document.createElement("small"), star = document.createElement("button");
    row.className = recSort() === "chan" ? "mapitem inchan" : "mapitem"; go.className = "item rec"; go.classList.toggle("fresh", i.t > recSeen); go.classList.toggle("on", recOpen === i.id);
    name.textContent = recSort() === "long" ? `${recWhen(t)}  ${i.name}` : t.toLocaleTimeString("pl-PL", { hour: "2-digit", minute: "2-digit" }) + (recSort() === "chan" ? "" : "  " + i.name);
    len.textContent = (i.digi ? i.digi + "  " : "") + mins(i.secs);
    go.title = `${mhz(i.f)} MHz, ${i.group || "Inne"}${i.db ? `, ${i.db} dB nad szumem` : ""}${i.tone ? `, ton ${i.tone.toLocaleString("pl-PL")} Hz` : ""}${i.digi ? ", " + i.digi : ""}`;
    go.setAttribute("aria-expanded", String(recOpen === i.id));
    go.append(name, len); go.onclick = () => openRec(i);
    if (i.text && recOpen !== i.id) { const said = document.createElement("em"); said.className = "said"; said.textContent = saidPart(i.text); go.append(said); }
    star.className = "icon edit"; star.textContent = i.keep ? "★" : "☆"; star.classList.toggle("kept", i.keep);
    star.title = i.keep ? "Zachowane na stałe" : "Zachowaj na stałe"; star.setAttribute("aria-label", star.title); star.setAttribute("aria-pressed", String(i.keep));
    star.onclick = () => recDo({ op: "keep", id: i.id, on: !i.keep });
    row.append(go, star); out.push(row);
    if (recOpen === i.id) {
      const bar = document.createElement("div"), save = document.createElement("a");
      save.href = recFile(i); save.download = recFile(i).slice(4); save.textContent = "Pobierz";
      bar.className = "recbar";
      bar.append(recBtn("Dostrój radio", () => { goMark(i); $("recdlg").close(); }), save,
        recBtn("Usuń", () => { if (i.keep && !confirm("To nagranie jest zachowane. Usunąć je?")) return; closeRec(); recDo({ op: "del", id: i.id }); }));
      if (i.text) { const said = document.createElement("p"), note = document.createElement("small"); said.textContent = i.text; note.textContent = "Tekst spisany automatycznie, bywa błędny."; said.append(note); bar.prepend(said); }
      let show = recAudio;
      if (i.kind === "obraz") {
        show = recBox.querySelector("a.pic");
        if (!show || show.dataset.id !== i.id) {
          show = document.createElement("a"); show.className = "pic"; show.dataset.id = i.id; show.href = recFile(i); show.target = "_blank"; show.title = "Otwórz w pełnym rozmiarze";
          const img = document.createElement("img"); img.src = recFile(i); img.alt = i.name; show.append(img);
        }
      }
      if (recBox.firstChild !== show || recBox.childElementCount !== 2) recBox.replaceChildren(show, bar);
      else recBox.lastChild.replaceWith(bar);
      out.push(recBox);
    }
  }
  return out;
}
// One row of the list per channel, under the name of its group.
function chanRows(list) {
  const by = new Map(), groups = new Map(), out = [];
  for (const i of list) by.set(chanKey(i), [...(by.get(chanKey(i)) || []), i]);
  for (const l of by.values()) { const g = l[0].group || "Inne"; groups.set(g, [...(groups.get(g) || []), l]); }
  const last = (g) => g === "Spoza mapy" || g === "Do sprawdzenia" ? 1 : 0;
  for (const [g, chans] of [...groups].sort(([a], [b]) => last(a) - last(b) || a.localeCompare(b, "pl"))) {
    const h = document.createElement("h3"); h.textContent = g; out.push(h);
    for (const l of chans) {
      const go = document.createElement("button"), name = document.createElement("span"), info = document.createElement("small"), fresh = l.filter((i) => i.t > recSeen).length, open = recChan === chanKey(l[0]);
      go.className = "item rec recchan"; go.classList.toggle("fresh", fresh > 0); go.classList.toggle("on", open);
      name.textContent = l[0].name;
      info.textContent = `${recCount(l.length)}${fresh && fresh < l.length ? ` (nowe: ${fresh})` : ""}, razem ${mins(l.reduce((a, i) => a + i.secs, 0))}, ostatnie ${recWhen(new Date(l[0].t * 1000))}`;
      go.append(name, info);
      go.title = `${mhz(l[0].f)} MHz`;
      go.setAttribute("aria-expanded", String(open));
      go.onclick = () => { closeRec(); recChan = open ? null : chanKey(l[0]); recShown = 25; showRecs(); };
      out.push(go);
      if (!open) continue;
      out.push(...recRows(l));
      if (l.length > recShown) { const more = recBtn(`Pokaż starsze (${l.length - recShown})`, () => { recShown += 50; showRecs(); }); more.classList.add("inchan"); out.push(more); }
    }
  }
  return out;
}
function showRecs() {
  for (const i of recData.items) {  // a channel named later gives its name to the older recordings too
    const m = i.group !== "Nastawione" && i.kind !== "obraz" && known.find((m) => m.f === i.f);
    if (m) { i.name = m.name; i.group = m.group; }
  }
  showTimers();
  showStats();
  showCarry();
  const d = recData;
  $("recon").checked = d.on;
  $("recstate").textContent = !d.on ? "Wyłączone." : d.full ? "Brak miejsca: zostały same zachowane nagrania. Usuń któreś, żeby nagrywać dalej."
    : d.state === "lost" ? "Skaner nie ma połączenia z odbiornikiem." : d.state === "empty" ? "Nie ma czego pilnować. Zaznacz coś niżej."
    : "Teraz czeka, bo ta strona jest otwarta. Zacznie, gdy wszyscy ją zamkną.";
  const fresh = d.items.filter((i) => i.t > recSeen && i.kind !== "inne" && (S.recScraps || !isScrap(i))).length;
  $("recnew").textContent = fresh; $("recnew").hidden = !fresh; $("recnew").title = "Nowe nagrania";
  const pick = $("recfilter").value, opts = [["", "Wszystko"], ["kept", "Z gwiazdką"], ...[...new Set(d.items.filter((i) => i.kind !== "inne").map((i) => i.group || "Inne"))].sort((a, b) => a.localeCompare(b, "pl")).map((g) => ["g:" + g, g]), ["data", "Próbki danych"]];
  $("recfilter").replaceChildren(...opts.map(([v, t]) => new Option(t, v)));
  $("recfilter").value = opts.some(([v]) => v === pick) ? pick : "";
  showFinds();
  const list = recList(), scraps = recPick().filter(isScrap).length, chan = recSort() === "chan";
  $("recscrapbox").hidden = !scraps; $("recscrapn").textContent = scraps;
  const out = chan ? chanRows(list) : recRows(list);
  if (!list.length) { const p = document.createElement("p"); p.className = "hint"; p.textContent = scraps ? "Są tu tylko strzępy." : d.items.length ? "Nic tu nie pasuje." : "Nie ma jeszcze żadnych nagrań. Skaner nagrywa dopiero wtedy, gdy ta strona jest wszędzie zamknięta albo uśpiona."; out.push(p); }
  // The player must not leave the page while the list is rebuilt, or the sound would stop.
  const box = $("recs"), keep = recBox.parentNode === box && out.includes(recBox);
  if (keep) {
    for (const el of [...box.children]) if (el !== recBox) el.remove();
    const k = out.indexOf(recBox);
    recBox.before(...out.slice(0, k)); recBox.after(...out.slice(k + 1));
  } else box.replaceChildren(...out);
  $("recmore").hidden = chan || list.length <= recShown;
  $("recgroups").replaceChildren(...d.groups.map((g) => {
    const l = document.createElement("label"), c = document.createElement("input"), n = document.createElement("small");
    l.className = "check"; c.type = "checkbox"; c.checked = g.on; n.textContent = g.n;
    c.onchange = () => recDo({ op: "group", name: g.name, on: c.checked });
    l.append(c, " " + g.name + " ", n);
    return l;
  }));
  $("recuse").textContent = `${d.count > d.items.length ? `Na liście jest ${recCount(d.items.length)} z ${d.count}. ` : ""}Zajęte ${Math.round(d.used / 1e6)} MB z ${Math.round(d.limit / 1e6)} MB. Gdy zabraknie miejsca, znikają najstarsze bez gwiazdki.`;
}
$("recon").onchange = (e) => recDo({ op: "on", on: e.target.checked });
$("recgo").onclick = () => {
  document.body.classList.remove("open");
  recShown = 25; recChan = null;
  $("recchain").checked = !!S.recChain; $("recscraps").checked = !!S.recScraps; $("recsort").value = S.recSort || "chan";
  $("recdlg").showModal();
  $("recdlg").scrollTop = 0;
  loadRecs();
};
$("recclose").onclick = () => $("recdlg").close();
$("recdlg").onclick = (e) => { if (e.target === $("recdlg")) $("recdlg").close(); };  // a tap beside the window
$("recdlg").onclose = () => {
  closeRec();
  if (!recData) return;
  if (recData.items.length) { recSeen = S.recSeen = Math.max(recSeen, recData.items[0].t); save(); }
  showRecs();
};
$("recchain").onchange = (e) => { S.recChain = e.target.checked; save(); };
$("recfind").oninput = $("recfilter").onchange = () => { recShown = 25; if (recData) showRecs(); };
$("recsort").onchange = () => { S.recSort = $("recsort").value; save(); closeRec(); recChan = null; recShown = 25; if (recData) showRecs(); };
$("recscraps").onchange = (e) => { S.recScraps = e.target.checked; save(); if (recData) showRecs(); };
$("recmore").onclick = () => { recShown += 50; showRecs(); };

$("liveskip").onclick = () => tour ? nextTour() : skipLive();
$("livestop").onclick = () => tour ? endTour() : endLive();
$("tourgo").onclick = startTour;
window.addEventListener("hashchange", () => { const l = fromLink(); if (l) { if (l.mode) setMode(l.mode); setFreq(l.f, true); showBand(); } });
$("share").onclick = async () => {
  const url = `${location.origin}${location.pathname}#${S.vfo / 1000}-${S.mode}`, text = `${mhz(S.vfo)} MHz`;
  try {
    if (navigator.share && matchMedia("(pointer: coarse)").matches) await navigator.share({ title: "MetroSDR", text, url });
    else { await navigator.clipboard.writeText(url); toast("Link do tej częstotliwości skopiowany"); }
  } catch (e) { if (e.name !== "AbortError") prompt("Link do tej częstotliwości:", url); }
};
$("tapeback").onclick = () => goBack(10);
$("tapehold").onclick = hold;
$("tapelive").onclick = goLive;
$("tapesave").onchange = (e) => { saveTape(+e.target.value); e.target.value = ""; };

// ------------------------------------------------------------------ go

$("volume").value = S.volume; $("automode").checked = S.auto; $("magnet").checked = S.magnet; $("stereo").checked = S.stereo;
$("contrast").value = S.contrast; $("bright").value = S.bright; $("speed").value = S.speed; $("idle").value = S.idle;
$("zoom").value = 100 * Math.log(rate / S.span) / Math.log(rate / 12000);
document.body.classList.toggle("muted", S.muted);
lastBand = bandAt(S.vfo);
makeLut(); showMode(); showFreq(); showBand(); showMarks(); setSql(S.sql, S.sqlOn);
new ResizeObserver(resize).observe(view);
async function loadSite() {   // where the receiver stands, names of local stations
  try {
    const r = await fetch("site.json", { cache: "no-store" }), s = r.ok ? await r.json() : {};
    if (s.home) HOME = [s.home.lat, s.home.lon];
    if (s.cities) CITIES = s.cities;
    if (s.features) $("recgo").hidden = !s.features.scanner;
    if (s.home && s.home.name && !CITIES.some((c) => c[0] === s.home.name)) CITIES.unshift([s.home.name, ...HOME]);
    for (const [f, name] of Object.entries(s.fm || {})) FM_NAMES[Math.round(f * 10)] = name;
  } catch { /* the built-in values will do */ }
}
// Features the owner may switch here; the work itself is done by metrosdr-apply on the server.
let featWas = "";
function showFeat(d, fill) {
  const busy = d.state.s === "working";
  if (fill) { $("fscan").checked = !!d.scanner; $("fgb").value = d.gb; $("fspeech").checked = !!d.speech; }
  for (const id of ["fscan", "fgb", "fspeech", "fgo"]) $(id).disabled = busy;
  $("fstate").textContent = busy ? "Zmieniam… Możesz zamknąć stronę, to potrwa samo." : d.state.s === "error" ? `Nie udało się: ${d.state.text}.` : featWas === "working" ? "Gotowe." : "";
  $("recgo").hidden = !d.scanner;
  $("feat").hidden = false;
  if (featWas === "working" && !busy && d.scanner) setTimeout(loadRecs, 3000);
  featWas = d.state.s;
  if (busy) setTimeout(loadFeat, 3000);
}
async function loadFeat(fill) {
  try {
    const r = await fetch("settings", { cache: "no-store" });
    if (!r.ok) throw new Error(r.status);
    const d = await r.json();
    showFeat(d, fill === true || (featWas === "working" && d.state.s !== "working"));
  } catch { if (featWas === "working") setTimeout(loadFeat, 5000); }
}
$("fscan").onchange = () => { if (!$("fscan").checked) $("fspeech").checked = false; };
$("fspeech").onchange = () => { if ($("fspeech").checked) $("fscan").checked = true; };
$("featform").onsubmit = async (e) => {
  e.preventDefault();
  $("fgo").disabled = true;
  const body = new URLSearchParams({ scanner: +$("fscan").checked, gb: $("fgb").value, speech: +$("fspeech").checked });
  try {
    const r = await fetch("settings", { method: "POST", body });
    if (!r.ok) throw new Error(r.status);
    showFeat(await r.json());
  } catch { $("fgo").disabled = false; $("fstate").textContent = "Nie udało się wysłać zmiany. Spróbuj jeszcze raz."; }
};
async function loadMe() {
  try {
    const r = await fetch("auth/me", { cache: "no-store" }), m = r.ok ? await r.json() : {};
    if (m.owner) loadFeat(true);
    if (!m.user) return;
    $("mename").textContent = m.guest ? `${m.user} (gość: bez zmian na mapie i w nagraniach)` : m.user;
    $("me").hidden = false;
  } catch { /* no login on this radio */ }
}
loadSite().then(checkOpus).then(connect);
loadMe();
loadMap();
loadRecs();
