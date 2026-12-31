<p align="center"><img src="docs/logo.svg" alt="MetroSDR" width="820"></p>

<p align="center">
  <a href="https://github.com/medklef/metrosdr/actions/workflows/test.yml"><img src="https://github.com/medklef/metrosdr/actions/workflows/test.yml/badge.svg" alt="Testy"></a>
  <img src="https://img.shields.io/badge/licencja-GPL--3.0-ffb454" alt="Licencja GPL-3.0">
  <img src="https://img.shields.io/badge/Linux-ARM%20i%20x86-5b9dff" alt="Linux, ARM i x86">
  <img src="https://img.shields.io/badge/odbiornik-RTL--SDR-57c785" alt="RTL-SDR">
</p>

**MetroSDR zamienia tani odbiornik RTL-SDR i mały komputer z Linuksem w radio, którego słuchasz w przeglądarce** – na komputerze i telefonie, w domu i poza nim. Gdy nikt nie słucha, samo pilnuje wybranych kanałów i nagrywa rozmowy.

*A browser-based SDR receiver for RTL-SDR dongles on Linux: waterfall, scanner with recordings, speech to text, decoders. The interface is currently in Polish only.*

<p align="center"><img src="docs/hero.webp" alt="Widmo i wodospad pasma 49 m, po lewej lista stacji, które właśnie nadają" width="920"></p>

[Co potrafi](#co-potrafi) · [Zrzuty](#zrzuty) · [Instalacja](#instalacja) · [Logowanie](#logowanie) · [Mapa częstotliwości](#mapa-częstotliwości) · [Prawo i prywatność](#prawo-i-prywatność)

## Co potrafi

| | |
|---|---|
| 📻 **Odbiór** | Od 0,5 do 1766 MHz: FM stereo z RDS, AM, NFM, SSB i CW. Widmo i wodospad, automatyczne strojenie, czyszczenie szumów, cofanie o 10 sekund. |
| 🔎 **Kto nadaje** | Sam znajduje sygnały w paśmie i pokazuje listę. Kliknięcie dostraja dokładnie do stacji. |
| ⏺️ **Skaner z nagrywaniem** | Gdy nikt nie słucha, krąży po kanałach z Twojej mapy i nagrywa rozmowy. Potrafi też nagrać coś o wybranej godzinie. |
| 📝 **Tekst z nagrań** | Whisper spisuje rozmowy na Twoim komputerze, nic nie jest nigdzie wysyłane. Nagrania można przeszukiwać po słowach. |
| 🧩 **Dekodery** | Morse, RTTY, FT8, SSTV, mapy pogodowe, tony CTCSS, samoloty (ADS-B), rozpoznawanie systemów cyfrowych. |
| 🗺️ **Własna mapa** | Częstotliwości w osobnym pliku, którym można się dzielić. |
| 👥 **Konta i goście** | Logowanie, konta gości i czasowe zaproszenia. |

Odbiornik jest jeden: kto przestroi pasmo, przestraja je wszystkim. Jednocześnie może słuchać do 8 osób.

## Zrzuty

<table>
  <tr>
    <td width="50%"><img src="docs/rec.webp" alt="Nagrania pogrupowane kanałami, pod każdym spisany tekst"><br><sub><b>Nagrania</b> ułożone kanałami, ze spisanym tekstem</sub></td>
    <td width="50%"><img src="docs/radar.webp" alt="Samoloty na okrągłym radarze z listą obok"><br><sub><b>Samoloty</b> na radarze (przyda się filtr lub antena na 1090 MHz)</sub></td>
  </tr>
  <tr>
    <td><img src="docs/ft.webp" alt="Stacje FT8 według kierunku i odległości"><br><sub><b>FT8:</b> kogo słychać, skąd i jak daleko</sub></td>
    <td align="center"><img src="docs/phone.webp" alt="Widmo na telefonie" width="44%"> <img src="docs/phone-rec.webp" alt="Nagrania na telefonie" width="44%"><br><sub><b>Na telefonie</b></sub></td>
  </tr>
</table>

<sub>Widmo pochodzi z prawdziwego odbiornika. Nagrania, samoloty i stacje FT8 na zrzutach są zmyślone.</sub>

## Czego potrzebujesz

- Tunera RTL-SDR (sprawdzony z RTL-SDR Blog V4) i anteny.
- Linuksa z systemd. Instalator sam dobiera pakiety w systemach z `apt`: Raspberry Pi OS, Debian, Ubuntu. Gdzie indziej trzeba je doinstalować samemu.
- Sprawdzony komputer to Raspberry Pi 4 z 4 GB pamięci. Zamiana mowy na tekst potrzebuje ok. 1,5 GB wolnej pamięci i 574 MB na dysku.

Windows i macOS nadają się do słuchania, ale nie na serwer.

## Instalacja

Pobierz program i uruchom instalator:

```bash
git clone https://github.com/medklef/metrosdr.git
```

```bash
cd metrosdr && sudo ./install.sh
```

Skrypt pyta o miejsce, rodzaj odbiornika, dostęp, logowanie, skaner, tekst z nagrań i mapę. Na końcu pokazuje podsumowanie i dopiero po potwierdzeniu coś zmienia.

## Późniejsze zmiany

```bash
sudo metrosdr-setup
```

```text
Ustawienia
  1) Miejsce:          Warszawa (52.23, 21.01)
  2) Odbiornik:        RTL-SDR Blog V4
  3) Dostęp:           sieć domowa, https, port 8443; logowanie: konta w programie
  4) Skaner, nagrania: tak, do 2 GB
  5) Tekst z nagrań:   nie
  6) Dodaj mapę:       nie

  z) Zastosuj zmiany   k) Konta   s) Stan usług   u) Odinstaluj   q) Wyjdź bez zmian
```

Każdą funkcję włączysz lub wyłączysz osobno. Skaner, limit nagrań i tekst z nagrań właściciel przełączy też na stronie, w części „Funkcje”; dostęp i logowanie zmienia się tylko tutaj. Mapa, nagrania i konta zostają, a to, czego dana funkcja potrzebuje, pobiera się dopiero po jej włączeniu. Jest tam też stan usług i odinstalowanie.

Nowa wersja programu: pobierz ją i uruchom jej `sudo ./install.sh`. Ustawienia zostaną wczytane.

## Logowanie

| Sposób | Dla kogo |
|---|---|
| **Konta w programie** | Najprościej: nazwa i hasło. |
| **GitHub** | Dodatek do kont. Wymaga stałego adresu https i własnej aplikacji OAuth; instalator mówi, co wpisać. Wchodzą tylko konta, które dodasz. |
| **Coś przed radiem** | Np. Cloudflare Access, Authelia lub oauth2-proxy (Google, GitHub i inne). Radio słucha wtedy na `127.0.0.1:8090`, a jeśli zechcesz, także w sieci domowej bez logowania. |
| **Bez logowania** | Tylko sieć domowa; adresy publiczne są odrzucane. |

```bash
sudo metrosdr-user add ala
```

```bash
sudo metrosdr-user add bob --guest
```

```bash
sudo metrosdr-user invite 24
```

Pierwsze pełne konto jest właścicielem i może przełączać funkcje na stronie; kolejne dodasz przez `sudo metrosdr-user owner NAZWA`. Gość słucha i stroi, ale nie zmienia mapy ani nagrań. Zaproszenie to link, który wpuszcza gościa na podaną liczbę godzin; działa u każdego, kto go dostanie. Pozostałe polecenia (`passwd`, `del`, `list`, konta z GitHuba) pokaże samo `sudo metrosdr-user`. Usunięcie konta lub zmiana hasła nie przerywa trwającego już odsłuchu.

**Dostęp spoza domu:** nie wystawiaj radia wprost do internetu. Użyj Tailscale (`tailscale serve 8090`) albo tunelu Cloudflare skierowanego na `http://127.0.0.1:8090`.

## Mapa częstotliwości

Twoja mapa to jeden plik, `/var/lib/metrosdr/map.json`, oddzielny od programu. Na stronie, w części „Mapa częstotliwości”, można ją pobrać jako JSON lub CSV i wczytać plik JSON od kogoś innego. Wczytanie dodaje tylko brakujące wpisy. Zanim się podzielisz, przejrzyj opisy: są w pliku razem z datami, kiedy coś było słychać.

W katalogu [examples](examples) jest mała przykładowa mapa z ogólnie znanymi kanałami: krótkofalowcy, CB, PMR, morski kanał 16 i stacja ISS. Instalator proponuje ją przy pierwszej instalacji, bo przy pustej mapie skaner nie ma czego nagrywać.

Nazwy lokalnych stacji FM, miasta na radarze i słowa podpowiadane Whisperowi można wpisać w `/etc/metrosdr/site.json`:

```json
{
  "fm": { "98.8": "Nazwa stacji" },
  "cities": [["Warszawa", 52.23, 21.01]],
  "speech": { "language": "pl", "groups": { "Kolej": { "language": "pl", "words": "dyżurny ruchu, semafor, nazwy stacji" } } }
}
```

## Co jest sprawdzone

- **Na co dzień:** wersja, z której powstał MetroSDR, odbiera, skanuje, nagrywa i spisuje rozmowy na Raspberry Pi 4 z RTL-SDR Blog V4.
- **Automatycznie przy każdej zmianie:** instalacja na czystym Ubuntu (x86 i ARM), logowanie, uprawnienia i jakość demodulacji na sztucznym sygnale.
- **Jeszcze nie:** inne odbiorniki, odbiór na zwykłym PC i logowanie przez prawdziwego GitHuba. Jeśli to sprawdzisz, napisz w Issues.

## Prawo i prywatność

Przepisy o słuchaniu, nagrywaniu i ujawnianiu cudzych rozmów radiowych różnią się między krajami. Sprawdź, co wolno u Ciebie. Nie publikuj nagrań ani spisanych rozmów, które nie były przeznaczone dla wszystkich.

## Budowa

| Katalog | Co robi |
|---|---|
| `server` | Odbiór i dekodery, C++17, port 9100 |
| `web` | Strona, zwykły JavaScript |
| `map` | Mapa częstotliwości, port 9110 |
| `rec` | Skaner, nagrania, tekst, port 9111 |
| `auth` | Logowanie, port 9112 |
| `deploy` | Usługi systemd i wzór ustawień nginx |

Wszystkie porty słuchają tylko na `127.0.0.1`; na zewnątrz wystawia je nginx.

## Licencja

GPL-3.0-or-later, treść w pliku [LICENSE](LICENSE). Tabele FT8 (`server/ft8_tables.h`) pochodzą z ft8_lib, © 2018 Kārlis Goba, licencja MIT.
