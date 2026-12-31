#!/bin/bash
# MetroSDR: installation, and every later change of settings (then it is called metrosdr-setup).
#   sudo ./install.sh            questions first, nothing is touched before the summary is accepted
#   sudo metrosdr-setup          later: a menu, each feature on its own
# WR_ROOT=DIR ./install.sh writes the files into DIR only: no packages, no services, no downloads (for tests).
set -euo pipefail
PATH=$PATH:/usr/local/sbin:/usr/local/bin   # a bare root shell may lack them, and metrosdr-user lives there
SRC=$(cd "$(dirname "$(readlink -f "$0")")" && pwd)
R=${WR_ROOT:-}
ENVF=$R/etc/metrosdr/metrosdr.env
SITE=$R/etc/metrosdr/site.json
LIB=$R/var/lib/metrosdr
OPT=$R/opt/metrosdr
DRIVER_TAG=v1.3.6   DRIVER_COMMIT=240bd0e1e6d9f64361b6949047468958cd08aa31
WHISPER_TAG=v1.9.6  WHISPER_COMMIT=96ec4d9823e9d0211944172da35f9f29134af990
MODEL=ggml-large-v3-turbo-q5_0.bin
MODEL_SUM=394221709cd5ad1f40c46e6031ca61bce88931e6e088c188294c6d5a55ffa7e2

HOME_NAME=Warszawa HOME_LAT=52.23 HOME_LON=21.01
DRIVER=system ACCESS=lan HTTPS_PORT=8443 CERT=/etc/metrosdr/cert.pem KEY=/etc/metrosdr/key.pem
AUTH=local GITHUB_ID= GITHUB_SECRET= PUBLIC_URL= OWNER= OWNER_HEADER=Cf-Access-Authenticated-User-Email
SCANNER=1 REC_GB=2 SPEECH=0
STATE=$R/etc/metrosdr/apply.json   WISH=$R/var/lib/metrosdr/request/new.json
NEWMAP=

say()  { printf '%s\n' "$*"; }
head1() { printf '\n\033[1m%s\033[0m\n' "$*"; }
die()  { WHY=$*; printf '\nBłąd: %s\n' "$*" >&2; exit 1; }
live() { [ -z "$R" ]; }

# ask VARIABLE "question" regex "what is wrong": Enter keeps the present value
ask() {
  local v
  while :; do
    read -r -p "$2 [${!1}]: " v || die "przerwano"
    v=${v:-${!1}}
    if [[ $v =~ ^($3)$ ]]; then printf -v "$1" %s "$v"; return; fi
    say "  $4"
  done
}
# choose VARIABLE "question" value "description" value "description"...: Enter keeps the present value
choose() {
  local var=$1 q=$2 i=0 n v; shift 2
  local vals=() ; say "$q"
  while [ $# -gt 0 ]; do i=$((i + 1)); vals+=("$1"); say "  $i) $2$([ "${!var}" = "$1" ] && echo '  ← teraz')"; shift 2; done
  while :; do
    read -r -p "Numer (Enter = bez zmian): " n || die "przerwano"
    [ -z "$n" ] && return
    if [[ $n =~ ^[0-9]$ ]] && [ "$n" -ge 1 ] && [ "$n" -le $i ]; then v=${vals[$((n - 1))]}; printf -v "$var" %s "$v"; return; fi
    say "  Wpisz numer od 1 do $i."
  done
}
yes_no() { local a; read -r -p "$1 [t/N]: " a || die "przerwano"; [[ $a =~ ^[tTyY] ]]; }
flag() { [ "$1" = 1 ] && echo tak || echo nie; }

# ---------------------------------------------------------------- questions

q_place() {
  head1 "Miejsce odbiornika"
  say "Służy do odległości i kierunków (samoloty, FT8). Wystarczy najbliższe miasto. Zobaczy je każdy, kto ma dostęp do radia."
  ask HOME_NAME "Nazwa miejsca" '[^"\\$`]{1,40}' 'Do 40 znaków, bez " \ $ i `.'
  ask HOME_LAT "Szerokość geograficzna, np. 52.23" '-?([0-8]?[0-9])(\.[0-9]{1,6})?' 'Liczba od -89 do 89, z kropką.'
  ask HOME_LON "Długość geograficzna, np. 21.01" '-?(1[0-7][0-9]|[0-9]{1,2})(\.[0-9]{1,6})?' 'Liczba od -179 do 179, z kropką.'
}
q_driver() {
  head1 "Odbiornik"
  choose DRIVER "Jaki masz odbiornik?" \
    system "Zwykły RTL-SDR (V3 i inne): sterownik z systemu" \
    blog   "RTL-SDR Blog V4: sterownik producenta, pobrany z GitHuba i zbudowany tutaj"
}
q_access() {
  head1 "Dostęp i logowanie"
  choose AUTH "Kto może słuchać?" \
    local   "Osoby z kontem w tym programie (nazwa i hasło, opcjonalnie też GitHub)" \
    outside "Logowanie sprawdza coś przed radiem, np. Cloudflare Access" \
    none    "Każdy w sieci domowej, bez logowania"
  if [ $AUTH = outside ]; then
    say "Radio będzie słuchać na 127.0.0.1:8090. Tam skieruj tunel lub serwer pośredniczący i sprawdź, czy naprawdę wymaga logowania."
    say "Na stronie można włączać i wyłączać funkcje. Właściciela radio poznaje po nagłówku, który dopisuje serwer logowania (Cloudflare Access: e-mail)."
    ask OWNER "E-mail lub nazwa właściciela (- = nikt)" '[A-Za-z0-9._%+@-]{0,100}' 'Litery, cyfry i znaki . _ % + @ -'
    [ "$OWNER" != - ] || OWNER=
    [ -z "$OWNER" ] || ask OWNER_HEADER "Nagłówek z tą nazwą" '[A-Za-z0-9-]{3,60}' 'Litery, cyfry i myślnik.'
    choose ACCESS "Czy wpuszczać też sieć domową, z pominięciem tego logowania?" \
      here "Nie, tylko przez logowanie" \
      lan  "Tak, przez https i bez logowania (funkcji na stronie nie da się tam przełączać)"
  else
    choose ACCESS "Skąd ma być dostępne?" \
      lan  "Z sieci domowej, przez https" \
      here "Tylko z tego komputera, pod 127.0.0.1:8090 (np. do tunelu lub Tailscale)"
  fi
  if [ $ACCESS = lan ]; then
    ask HTTPS_PORT "Port https" '[1-9][0-9]{1,4}' 'Liczba, np. 8443.'
    local own=self; [ "$CERT" = /etc/metrosdr/cert.pem ] || own=own
    choose own "Certyfikat https (bez https przeglądarka nie odtworzy dźwięku)" \
      self "Utwórz własny; przeglądarka raz pokaże ostrzeżenie" own "Mam swój plik"
    if [ $own = own ]; then
      ask CERT "Plik certyfikatu" '/[^"\\$` ]+' 'Pełna ścieżka, bez spacji.'
      ask KEY "Plik klucza" '/[^"\\$` ]+' 'Pełna ścieżka, bez spacji.'
      { [ -r "$CERT" ] && [ -r "$KEY" ]; } || die "nie mogę odczytać certyfikatu lub klucza"
    else CERT=/etc/metrosdr/cert.pem KEY=/etc/metrosdr/key.pem; fi
  fi
  if [ $AUTH = local ]; then
    local gh=0; [ -n "$GITHUB_ID" ] && gh=1
    choose gh "Dodać też logowanie przez GitHub?" 0 "Nie" 1 "Tak (wymaga własnej aplikacji OAuth na GitHubie)"
    if [ $gh = 1 ]; then
      ask PUBLIC_URL "Adres radia w przeglądarce, np. https://radio.example.com" 'https://[A-Za-z0-9.:-]+' 'Adres zaczyna się od https:// i nie ma nic po nazwie.'
      say "Na https://github.com/settings/developers utwórz „OAuth App” i jako „Authorization callback URL” podaj:"
      say "  $PUBLIC_URL/login/github/back"
      ask GITHUB_ID "Client ID" '[A-Za-z0-9._-]{8,60}' 'Skopiuj Client ID z GitHuba.'
      local s; read -r -s -p "Client secret (nie będzie widać; Enter = bez zmian): " s; echo
      s=${s:-$GITHUB_SECRET}
      [[ $s =~ ^[A-Za-z0-9_-]{20,100}$ ]] || die "to nie wygląda na client secret"
      GITHUB_SECRET=$s
    else GITHUB_ID= GITHUB_SECRET=; fi
  fi
}
q_scanner() {
  head1 "Skaner i nagrania"
  say "Gdy nikt nie słucha, skaner krąży po kanałach z mapy i nagrywa rozmowy. Sprawdź, co wolno nagrywać tam, gdzie mieszkasz."
  choose SCANNER "Włączyć skaner?" 1 "Tak" 0 "Nie"
  if [ $SCANNER = 1 ]; then ask REC_GB "Ile GB na nagrania (najstarsze znikają same)" '[1-9][0-9]{0,2}' 'Liczba od 1 do 999.'
  else SPEECH=0; fi
}
q_speech() {
  head1 "Tekst z nagrań"
  say "Whisper działa na tym komputerze, nic nie jest wysyłane. Pobiera 574 MB, buduje się kilkanaście minut i potrzebuje ok. 1,5 GB wolnej pamięci."
  choose SPEECH "Spisywać rozmowy z nagrań?" 0 "Nie" 1 "Tak"
  if [ $SPEECH = 1 ] && [ $SCANNER = 0 ]; then say "To wymaga skanera, więc włączam też skaner."; SCANNER=1; fi
}
q_map() {
  head1 "Mapa częstotliwości"
  say "Mapa to osobny plik: $LIB/map.json. Dodanie innej mapy nie zmienia wpisów, które już masz."
  say "Skaner nagrywa tylko z kanałów na mapie i w ich pobliżu, więc przy pustej mapie nie ma czego nagrywać."
  local what=example; NEWMAP=
  [ ! -s "$LIB/map.json" ] || what=none
  choose what "Dodać gotową mapę?" \
    example "Przykładową: kilka ogólnie znanych kanałów (CB, PMR, krótkofalowcy, morski 16)" \
    file    "Z pliku JSON, np. od kogoś" \
    none    "Nie"
  [ $what != example ] || NEWMAP=$SRC/examples/mapa.json
  if [ $what = file ]; then
    ask NEWMAP "Pełna ścieżka pliku" '/.+' 'Ścieżka zaczyna się od /.'
    [ -r "$NEWMAP" ] || { say "Nie mogę odczytać tego pliku, pomijam."; NEWMAP=; }
  fi
}

summary() {
  head1 "Ustawienia"
  say "  1) Miejsce:          $HOME_NAME ($HOME_LAT, $HOME_LON)"
  say "  2) Odbiornik:        $([ $DRIVER = blog ] && echo 'RTL-SDR Blog V4' || echo 'zwykły RTL-SDR')"
  say "  3) Dostęp:           $([ $ACCESS = lan ] && echo "sieć domowa, https, port $HTTPS_PORT" || echo 'tylko ten komputer, 127.0.0.1:8090'); logowanie: $(case $AUTH in local) [ -n "$GITHUB_ID" ] && echo 'konta w programie i GitHub' || echo 'konta w programie';; outside) echo 'sprawdza ktoś przed radiem';; none) echo 'brak';; esac)"
  say "  4) Skaner, nagrania: $(flag $SCANNER)$([ $SCANNER = 1 ] && echo ", do $REC_GB GB")"
  say "  5) Tekst z nagrań:   $(flag $SPEECH)"
  say "  6) Dodaj mapę:       $([ "$NEWMAP" = "$SRC/examples/mapa.json" ] && echo przykładowa || echo "${NEWMAP:-nie}")"
}

# ---------------------------------------------------------------- work

fetch_source() {  # address tag commit directory: exactly the version this was tested with
  rm -rf "$4"
  git -c advice.detachedHead=false clone -q --depth 1 --branch "$2" "$1" "$4"
  [ "$(git -C "$4" rev-parse HEAD)" = "$3" ] || die "pobrane źródła $1 są inne niż oczekiwane"
}
packages() {
  live || return 0
  local p=(g++ make nginx openssl python3 python3-numpy libfftw3-dev libopus-dev libssl-dev)
  [ $DRIVER = system ] && p+=(librtlsdr-dev)
  [ $DRIVER = blog ] && p+=(git cmake pkg-config libusb-1.0-0-dev)
  [ $SPEECH = 1 ] && p+=(git cmake curl)
  if command -v apt-get >/dev/null; then
    apt-get update -q </dev/null; DEBIAN_FRONTEND=noninteractive apt-get install -y -q "${p[@]}" </dev/null
  else
    say "Ten system nie ma apt. Potrzebne są odpowiedniki pakietów: ${p[*]}"
    yes_no "Są już zainstalowane?" || die "zainstaluj je i uruchom skrypt ponownie"
  fi
}
driver() {
  live || return 0
  if [ $DRIVER = blog ] && [ "$(cat /etc/metrosdr/driver 2>/dev/null)" != $DRIVER_COMMIT ]; then
    head1 "Sterownik RTL-SDR Blog"
    local d; d=$(mktemp -d)
    fetch_source https://github.com/rtlsdrblog/rtl-sdr-blog $DRIVER_TAG $DRIVER_COMMIT "$d/src"
    cmake -S "$d/src" -B "$d/build" -DCMAKE_BUILD_TYPE=Release -DDETACH_KERNEL_DRIVER=ON >/dev/null
    cmake --build "$d/build" -j"$(nproc)" >/dev/null
    cmake --install "$d/build" >/dev/null
    ldconfig; rm -rf "$d"
    echo $DRIVER_COMMIT > /etc/metrosdr/driver; rm -f "$OPT/metrosdr"
  fi
  # The system's TV driver would take the dongle for itself.
  printf 'blacklist dvb_usb_rtl28xxu\n' > /etc/modprobe.d/metrosdr.conf
  modprobe -r dvb_usb_rtl28xxu 2>/dev/null || true
  printf 'SUBSYSTEM=="usb", ATTRS{idVendor}=="0bda", ATTRS{idProduct}=="%s", GROUP="metrosdr", MODE="0660"\n' 2838 2832 > /etc/udev/rules.d/60-metrosdr.rules
  udevadm control --reload 2>/dev/null || true; udevadm trigger --subsystem-match=usb 2>/dev/null || true
}
speech() {
  { live && [ $SPEECH = 1 ]; } || return 0
  if [ ! -x $OPT/whisper-cli ] || [ ! -s $OPT/whisper/$MODEL ]; then
    [ "$(df -Pk $OPT | awk 'NR==2 {print $4}')" -gt 2000000 ] || die "za mało miejsca na dysku, potrzeba 2 GB"
    [ "$(awk '/MemTotal/ {print $2}' /proc/meminfo)" -gt 1800000 ] || die "za mało pamięci, potrzeba co najmniej 2 GB"
  fi
  if [ ! -x $OPT/whisper-cli ]; then
    head1 "Whisper (może potrwać kilkanaście minut)"
    local d; d=$(mktemp -d)
    fetch_source https://github.com/ggml-org/whisper.cpp $WHISPER_TAG $WHISPER_COMMIT "$d/src"
    cmake -S "$d/src" -B "$d/build" -DCMAKE_BUILD_TYPE=Release -DBUILD_SHARED_LIBS=OFF -DWHISPER_BUILD_TESTS=OFF >/dev/null
    nice -n 15 cmake --build "$d/build" -j"$(nproc)" --target whisper-cli >/dev/null
    install -m755 "$(find "$d/build" -name whisper-cli -type f | head -1)" $OPT/whisper-cli
    rm -rf "$d"
  fi
  local m=$OPT/whisper/$MODEL
  if [ ! -s $m ]; then
    install -d $OPT/whisper
    curl -fL --progress-bar -o $m.part "https://huggingface.co/ggerganov/whisper.cpp/resolve/main/$MODEL"
    echo "$MODEL_SUM  $m.part" | sha256sum -c --quiet || { rm -f $m.part; die "pobrany model jest uszkodzony, uruchom skrypt ponownie"; }
    chmod 644 $m.part; mv $m.part $m
  fi
}
settings() {
  install -d "$R/etc/metrosdr"
  ( umask 027; for k in HOME_NAME HOME_LAT HOME_LON DRIVER ACCESS HTTPS_PORT CERT KEY AUTH GITHUB_ID GITHUB_SECRET PUBLIC_URL OWNER OWNER_HEADER SCANNER REC_GB SPEECH; do printf '%s="%s"\n' $k "${!k}"; done > "$ENVF.tmp"
    printf 'REC_LIMIT="%s"\n' $((REC_GB * 1000000000)) >> "$ENVF.tmp" )
  mv "$ENVF.tmp" "$ENVF"
  live && chown root:metrosdr "$ENVF"
  # Names of stations, cities and words for Whisper were put there by hand: they stay.
  N=$HOME_NAME LA=$HOME_LAT LO=$HOME_LON REC=$SCANNER GB=$REC_GB SP=$SPEECH python3 - "$SITE" <<'P'
import json, os, sys
try:
    with open(sys.argv[1], encoding="utf-8") as f: d = json.load(f)
except FileNotFoundError: d = {"fm": {}, "speech": {"language": "pl", "groups": {}}}
d["home"] = {"name": os.environ["N"], "lat": float(os.environ["LA"]), "lon": float(os.environ["LO"])}
d.pop("recordings", None)
d["features"] = {"scanner": int(os.environ["REC"]), "gb": int(os.environ["GB"]), "speech": int(os.environ["SP"])}
with open(sys.argv[1] + ".tmp", "w", encoding="utf-8") as f: json.dump(d, f, ensure_ascii=False, indent=1)
os.replace(sys.argv[1] + ".tmp", sys.argv[1])
P
  chmod 644 "$SITE"
}
program() {
  head1 "Program"
  install -d "$OPT" "$R/var/www/metrosdr" "$R/usr/local/bin" "$R/etc/systemd/system" "$R/etc/nginx/sites-available" "$R/etc/nginx/sites-enabled"
  if [ "$SRC" != "$OPT/src" ]; then   # kept, so that metrosdr-setup works without the downloaded directory
    rm -rf "$OPT/src"; install -d "$OPT/src"
    ( cd "$SRC"; cp -R install.sh LICENSE README.md server web map rec auth deploy examples "$OPT/src/" )
    rm -f "$OPT/metrosdr" "$OPT/src/server/metrosdr"
  fi
  if [ ! -x "$OPT/metrosdr" ]; then
    make -s -B -C "$OPT/src/server"
    install -m755 "$OPT/src/server/metrosdr" "$OPT/metrosdr"
  fi
  local s=$OPT/src v
  install -m644 "$s"/map/map.py "$s"/auth/auth.py "$s"/rec/{rec,fax,finds,bands,text}.py "$OPT/"
  # Every version of the scripts gets its own address, so that no browser mixes an old one with a new page.
  v=$(cat "$s"/web/* | md5sum | cut -c1-10)
  install -m644 "$s"/web/*.js "$s"/web/*.css "$R/var/www/metrosdr/"
  sed -E "s/(style\.css|bands\.js|app\.js)\"/\1?v=$v\"/" "$s/web/index.html" > "$R/var/www/metrosdr/index.html"
  chmod 644 "$R/var/www/metrosdr/index.html"
  install -m644 "$s"/deploy/*.service "$s"/deploy/*.path "$R/etc/systemd/system/"
  printf '#!/bin/sh\nexec /opt/metrosdr/src/install.sh "$@"\n' > "$R/usr/local/bin/metrosdr-setup"
  printf '#!/bin/sh\n[ "$(id -u)" = 0 ] || { echo "Uruchom przez sudo."; exit 1; }\nset -a; . /etc/metrosdr/metrosdr.env; set +a\ncd /\nexec runuser -u metrosdr -- python3 /opt/metrosdr/auth.py "$@"\n' > "$R/usr/local/bin/metrosdr-user"
  chmod 755 "$R/usr/local/bin/metrosdr-setup" "$R/usr/local/bin/metrosdr-user" "$s/install.sh"
}
web_server() {
  if [ $ACCESS = lan ] && [ "$CERT" = /etc/metrosdr/cert.pem ] && [ ! -s "$R$CERT" ]; then
    local h names; h=$(hostname); names="DNS:$h,DNS:$h.local"
    for i in $(hostname -I 2>/dev/null); do names+=",IP:$i"; done
    openssl req -x509 -newkey ec -pkeyopt ec_paramgen_curve:prime256v1 -nodes -days 825 -subj "/CN=$h" -addext "subjectAltName=$names" -keyout "$R$KEY" -out "$R$CERT" 2>/dev/null
    chmod 600 "$R$KEY"
  fi
  local drop=()
  [ $ACCESS = lan ] || drop+=(-e '/#LAN$/d')
  [ $AUTH = none ] || drop+=(-e '/#OPEN$/d')
  [ $AUTH = outside ] || drop+=(-e '/#OUTSIDE$/d')
  local h=${OWNER_HEADER//-/_}
  sed "${drop[@]}" -e "s|@PORT@|$HTTPS_PORT|; s|@CERT@|$CERT|; s|@KEY@|$KEY|; s|@OWNER_HEADER@|$OWNER_HEADER|; s|@OWNER_VAR@|http_${h,,}|; s/ *#\(LAN\|OPEN\|OUTSIDE\)\$//" "$OPT/src/deploy/nginx.conf.in" > "$R/etc/nginx/sites-available/metrosdr"
  ln -sf ../sites-available/metrosdr "$R/etc/nginx/sites-enabled/metrosdr"
}
services() {
  live || return 0
  nginx -t -q || die "nginx nie przyjął ustawień (komunikat powyżej)"
  systemctl daemon-reload
  systemctl enable -q metrosdr metrosdr-map metrosdr-auth nginx
  systemctl restart metrosdr metrosdr-map metrosdr-auth
  systemctl enable -q --now metrosdr-apply.path
  feature rec $SCANNER; feature text $SPEECH
  systemctl reload-or-restart nginx
}
feature() {
  if [ $2 = 1 ]; then systemctl enable -q metrosdr-$1; systemctl restart metrosdr-$1
  else systemctl disable -q --now metrosdr-$1 2>/dev/null || true; fi
}

# The owner's wish from the page. It was written by the service that talks to the network, so nothing in it is
# trusted: three numbers in their ranges are all that is taken. Passwords, access and addresses cannot be changed this way.
report() { printf '{"s": "%s", "text": "%s"}\n' "$1" "$(printf %s "${2:-}" | tr -d '"\\\n' | cut -c1-200)" > "$STATE.tmp"; chmod 644 "$STATE.tmp"; mv "$STATE.tmp" "$STATE"; }
wish() {
  WHY="nieznany błąd, szczegóły: sudo journalctl -u metrosdr-apply"
  trap '[ $? = 0 ] || report error "$WHY"' EXIT
  report working
  local v old="$SCANNER $REC_GB" oldtext=$SPEECH
  v=$(python3 -I - "$WISH" <<'P'
import json, os, stat, sys
fd = os.open(sys.argv[1], os.O_RDONLY | os.O_NOFOLLOW | os.O_NONBLOCK)
if not stat.S_ISREG(os.fstat(fd).st_mode): sys.exit(1)
b = os.read(fd, 1000); os.unlink(sys.argv[1]); d = json.loads(b)
v = [d["scanner"], d["gb"], d["speech"]]
if not all(type(x) is int for x in v) or v[0] not in (0, 1) or not 1 <= v[1] <= 999 or v[2] not in (0, 1): sys.exit(1)
print(*v)
P
  ) || { rm -rf "$WISH"; die "niezrozumiałe życzenie"; }
  read -r SCANNER REC_GB SPEECH <<< "$v"
  [ $SCANNER = 1 ] || SPEECH=0
  if [ $SPEECH = 1 ] && { [ ! -x $OPT/whisper-cli ] || [ ! -s $OPT/whisper/$MODEL ]; }; then packages; speech; fi
  settings
  if live; then
    [ "$old" = "$SCANNER $REC_GB" ] || feature rec $SCANNER     # a restart would cut a recording short
    [ "$oldtext" = $SPEECH ] || feature text $SPEECH
  fi
  report ok
}
add_map() {
  [ -n "$NEWMAP" ] && live || return 0
  python3 - "$NEWMAP" <<'P' || say "Nie udało się dodać mapy z $NEWMAP. Można to zrobić później na stronie radia."
import json, sys, time, urllib.request
with open(sys.argv[1], encoding="utf-8") as f: d = json.load(f)
body = json.dumps({"op": "import", "items": d if isinstance(d, list) else d["items"]}).encode()
for k in range(20):
    try:
        n = len(json.load(urllib.request.urlopen("http://127.0.0.1:9110/map"))["items"]); break
    except OSError: time.sleep(.5)
r = json.load(urllib.request.urlopen(urllib.request.Request("http://127.0.0.1:9110/map", body, {"Content-Type": "application/json"})))
print("Dodano wpisów do mapy:", len(r["items"]) - n)
P
  NEWMAP=
}
first_account() {
  { live && [ $AUTH = local ]; } || return 0
  [ -z "$(metrosdr-user list)" ] || return 0
  head1 "Pierwsze konto"
  local user=admin
  ask user "Nazwa" '[A-Za-z0-9._-]{1,40}' 'Litery, cyfry, kropka, myślnik.'
  until metrosdr-user add "$user"; do yes_no "Spróbować jeszcze raz?" || { say "Konto dodasz przez: sudo metrosdr-user add NAZWA"; break; }; done
  [ -z "$GITHUB_ID" ] || say "Konta z GitHuba wpuszczasz przez: sudo metrosdr-user add NAZWA --github"
}
apply() {
  if live; then id metrosdr >/dev/null 2>&1 || useradd --system --home-dir /var/lib/metrosdr --shell /usr/sbin/nologin metrosdr; fi
  packages; settings; driver; program; speech; web_server; services; add_map; first_account
  head1 "Gotowe"
  [ $ACCESS = lan ] && say "Radio: https://$(hostname).local:$HTTPS_PORT (albo adres IP tego komputera)"
  [ $ACCESS = here ] && say "Radio: http://127.0.0.1:8090, tylko z tego komputera"
  say "Zmiana ustawień i funkcji: sudo metrosdr-setup"
  [ $AUTH = local ] && say "Konta i zaproszenia:       sudo metrosdr-user"
  return 0
}
remove() {
  yes_no "Usunąć program? Mapa, nagrania, konta i ustawienia zostaną" || return 0
  systemctl disable -q --now metrosdr-apply.path metrosdr-text metrosdr-rec metrosdr-auth metrosdr-map metrosdr 2>/dev/null || true
  rm -f /etc/systemd/system/metrosdr{,-map,-auth,-rec,-text,-apply}.service /etc/systemd/system/metrosdr-apply.path /etc/nginx/sites-{enabled,available}/metrosdr /etc/udev/rules.d/60-metrosdr.rules /etc/modprobe.d/metrosdr.conf /usr/local/bin/metrosdr-{setup,user}
  rm -rf /opt/metrosdr /var/www/metrosdr
  systemctl daemon-reload; systemctl reload nginx 2>/dev/null || true
  say "Usunięto. Dane zostały w /var/lib/metrosdr, a ustawienia w /etc/metrosdr."
  exit 0
}
accounts() { say; metrosdr-user list; say; metrosdr-user || true; }
state() { local s; for s in metrosdr metrosdr-map metrosdr-auth metrosdr-rec metrosdr-text nginx; do printf '  %-15s %s\n' $s "$(systemctl is-active $s 2>/dev/null)"; done; }

# ---------------------------------------------------------------- start

main() {
  if live; then
    [ "$(id -u)" = 0 ] || die "uruchom przez sudo"
    [ -d /run/systemd/system ] || die "potrzebny jest Linux z systemd"
    if [ ! -e "$ENVF" ] && ss -ltn 2>/dev/null | grep -qE '127\.0\.0\.1:(9100|9110|9111|9112|8090) '; then
      die "któryś z portów 9100, 9110-9112 lub 8090 jest już zajęty, może przez inne radio na tym komputerze; niczego nie zmieniam"
    fi
  fi
  local first=1 c
  if [ -e "$ENVF" ]; then first=0; . "$ENVF"; fi
  if [ "${1:-}" = --wish ]; then [ $first = 0 ] || die "najpierw instalacja"; wish; return; fi
  if [ $first = 1 ]; then
    head1 "MetroSDR: instalacja"
    say "Kilka pytań. Enter zostawia wartość w nawiasie. Wszystko można zmienić później."
    q_place; q_driver; q_access; q_scanner; [ $SCANNER = 0 ] || q_speech; q_map
  fi
  while :; do
    summary
    say
    if [ $first = 1 ]; then say "  i) Instaluj    q) Wyjdź bez zmian    albo numer, żeby poprawić"
    else say "  z) Zastosuj zmiany   k) Konta   s) Stan usług   u) Odinstaluj   q) Wyjdź bez zmian   albo numer, żeby zmienić"; fi
    read -r -p "Wybór: " c || die "przerwano"
    case $c in
      1) q_place ;; 2) q_driver ;; 3) q_access ;; 4) q_scanner ;; 5) q_speech ;; 6) q_map ;;
      i|z) apply; return ;;
      q) say "Nic nie zmieniono."; return ;;
      k) if [ $first = 0 ] && live; then accounts; fi ;;
      s) if live; then state; fi ;;
      u) if [ $first = 0 ] && live; then remove; fi ;;
      *) say "Nie ma takiej opcji." ;;
    esac
  done
}
main "$@"
