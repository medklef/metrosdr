// Band plan (Poland / IARU region 1). Edit here to add bands or channels.
// [start MHz, stop MHz, name, group, mode, filter Hz, step Hz, start frequency MHz, channels?]
// mode null = digital or encrypted, there is nothing to listen to.
"use strict";
const GROUPS = {
  r: ["Radio", "#5b9dff"], a: ["Lotnictwo", "#ff9d3c"], h: ["Krótkofalowcy", "#57c785"], f: ["Bez licencji", "#f2d14b"],
  m: ["Morskie i kolej", "#37cfe0"], s: ["Satelity i pomiary", "#b98bff"], x: ["Cyfrowe (bez odsłuchu)", "#7d8898"],
};
const pmr = Array.from({ length: 16 }, (_, i) => [`PMR ${i + 1}`, 446.00625 + i * 0.0125]);
const BANDS = [
  [0.5265, 1.6065, "Fale średnie", "r", "AM", 9000, 9000, 0.999],
  [2.3, 2.495, "Rozgłośnie 120 m", "r", "AM", 9000, 5000, 2.4],
  [3.2, 3.4, "Rozgłośnie 90 m", "r", "AM", 9000, 5000, 3.3],
  [3.9, 4.0, "Rozgłośnie 75 m", "r", "AM", 9000, 5000, 3.955],
  [4.75, 5.06, "Rozgłośnie 60 m", "r", "AM", 9000, 5000, 4.9],
  [5.9, 6.2, "Rozgłośnie 49 m", "r", "AM", 9000, 5000, 6.07],
  [7.2, 7.45, "Rozgłośnie 41 m", "r", "AM", 9000, 5000, 7.3],
  [9.4, 9.9, "Rozgłośnie 31 m", "r", "AM", 9000, 5000, 9.6],
  [11.6, 12.1, "Rozgłośnie 25 m", "r", "AM", 9000, 5000, 11.8],
  [13.57, 13.87, "Rozgłośnie 22 m", "r", "AM", 9000, 5000, 13.7],
  [15.1, 15.8, "Rozgłośnie 19 m", "r", "AM", 9000, 5000, 15.4],
  [17.48, 17.9, "Rozgłośnie 16 m", "r", "AM", 9000, 5000, 17.7],
  [21.45, 21.85, "Rozgłośnie 13 m", "r", "AM", 9000, 5000, 21.6],
  [87.5, 108, "Radio FM", "r", "WFM", 200000, 100000, 97.5],
  [108, 118, "Radiolatarnie", "a", "AM", 8000, 50000, 113],
  [118, 137, "Lotnicze", "a", "AM", 8000, 25000, 121.5, [["Alarmowa", 121.5], ["Między załogami", 123.45]]],
  [225, 380, "Wojskowe", "a", "AM", 12000, 25000, 243, [["Alarmowa", 243]]],
  [1089, 1091, "ADS-B", "x", null],
  [1.81, 2.0, "160 m", "h", "LSB", 2700, 100, 1.85],
  [3.5, 3.8, "80 m", "h", "LSB", 2700, 100, 3.7],
  [5.3515, 5.3665, "60 m", "h", "USB", 2700, 100, 5.354],
  [7.0, 7.2, "40 m", "h", "LSB", 2700, 100, 7.1],
  [10.1, 10.15, "30 m", "h", "CW", 500, 100, 10.12],
  [14.0, 14.35, "20 m", "h", "USB", 2700, 100, 14.2],
  [18.068, 18.168, "17 m", "h", "USB", 2700, 100, 18.13],
  [21.0, 21.45, "15 m", "h", "USB", 2700, 100, 21.25],
  [24.89, 24.99, "12 m", "h", "USB", 2700, 100, 24.95],
  [28.0, 29.7, "10 m", "h", "USB", 2700, 100, 28.5],
  [50, 52, "6 m", "h", "USB", 2700, 100, 50.15],
  [144, 146, "2 m", "h", "NFM", 12500, 12500, 145.5, [["Wywoławcza", 145.5], ["ISS", 145.8]]],
  [430, 440, "70 cm", "h", "NFM", 12500, 12500, 433.5, [["Wywoławcza", 433.5]]],
  [1240, 1300, "23 cm", "h", "NFM", 12500, 12500, 1297.5],
  [26.96, 27.41, "CB radio", "f", "AM", 9000, 10000, 27.18, [["19 drogowy", 27.18], ["9 ratunkowy", 27.06], ["Kanał 28", 27.275]]],
  [433.05, 434.79, "Piloty, czujniki", "f", "NFM", 12500, 25000, 433.92],
  [446.0, 446.2, "PMR446", "f", "NFM", 12500, 12500, 446.00625, pmr],
  [863, 870, "Czujniki 868", "f", "NFM", 12500, 25000, 868.3],
  [150, 156, "Kolej", "m", "NFM", 12500, 25000, 150.1],
  [156, 162.05, "Morskie", "m", "NFM", 16000, 25000, 156.8, [["16 wywoławczy", 156.8], ["Kanał 6", 156.3]]],
  [161.95, 162.05, "AIS (statki)", "x", null],
  // The German weather service's teleprinter, day and night: forecasts for the North Sea and the Baltic. Tuned so that the tones are at 575 and 1025 Hz.
  [4.5819, 4.5845, "Pogoda morska 4,6 MHz", "m", "USB", 1300, 100, 4.5822], [7.6449, 7.6475, "Pogoda morska 7,6 MHz", "m", "USB", 1300, 100, 7.6452],
  [10.0997, 10.1, "Pogoda morska 10,1 MHz", "m", "USB", 1300, 100, 10.0999],
  [137, 138, "Pogodowe", "s", "NFM", 38000, 5000, 137.1],
  [400.15, 406, "Radiosondy", "s", "NFM", 12500, 10000, 403],
  [1420, 1421, "Linia wodoru", "s", "USB", 2700, 1000, 1420.4],
  [174, 225, "Radio DAB+", "x", null], [380, 400, "TETRA (służby)", "x", null], [470, 694, "Telewizja DVB-T2", "x", null],
  [791, 821, "LTE 800", "x", null], [925, 960, "GSM / LTE 900", "x", null], [1574.4, 1576.4, "GPS", "x", null],
].map(([lo, hi, name, group, mode, bw, step, go, channels]) =>
  ({ lo: lo * 1e6, hi: hi * 1e6, name, group, mode, bw, step, go: go * 1e6, tty: name.startsWith("Pogoda morska"), channels: (channels || []).map(([n, f]) => [n, Math.round(f * 1e6)]) }));

// Where to look for transmissions inside a band. Amateur bands are split by custom (IARU region 1):
// Morse at the bottom, then computers, then voices. [Morse from, to, voice from, to] in MHz.
const HAM = {
  "160 m": [1.81, 1.838, 1.843, 2.0], "80 m": [3.5, 3.57, 3.6, 3.8], "60 m": [0, 0, 5.354, 5.366], "40 m": [7.0, 7.04, 7.053, 7.2],
  "30 m": [10.1, 10.13, 0, 0], "20 m": [14.0, 14.07, 14.101, 14.35], "17 m": [18.068, 18.095, 18.111, 18.168],
  "15 m": [21.0, 21.07, 21.151, 21.45], "12 m": [24.89, 24.915, 24.931, 24.99], "10 m": [28.0, 28.07, 28.3, 29.1], "6 m": [50.0, 50.1, 50.1, 50.5],
};
for (const b of BANDS) {
  const h = b.group === "h" && HAM[b.name];
  b.zones = !h ? [{ lo: b.lo, hi: b.hi, mode: b.mode, bw: b.bw, step: b.step, go: b.go }] : [
    { lo: h[0] * 1e6, hi: h[1] * 1e6, mode: "CW", bw: 500, step: 10, go: 0 },
    { lo: h[2] * 1e6, hi: h[3] * 1e6, mode: b.mode === "CW" ? "USB" : b.mode, bw: 2700, step: 100, go: 0 },
  ].filter((z) => z.hi);
}

// The narrowest matching band wins, so PMR446 or AIS beats a wide band around it.
function bandAt(f) {
  let best = null;
  for (const b of BANDS) if (f >= b.lo && f <= b.hi && (!best || b.hi - b.lo < best.hi - best.lo)) best = b;
  return best;
}

// Names of the local FM stations come from site.json (key: tenths of a MHz); others are learned from RDS.
let FM_NAMES = {};

// FT8: where everybody sends (dial frequency in kHz, upper sideband).
const FT8 = [["160 m", 1840], ["80 m", 3573], ["60 m", 5357], ["40 m", 7074], ["30 m", 10136], ["20 m", 14074], ["17 m", 18100], ["15 m", 21074], ["12 m", 24915], ["10 m", 28074], ["6 m", 50313], ["2 m", 144174]];
// Countries by the beginning of an amateur call sign. The longest match wins; "SN-SR" means SN, SO, SP, SQ, SR.
const PREFIXES = `Polska SN-SR,HF,3Z|Niemcy DA-DR|Czechy OK-OL|Słowacja OM|Austria OE|Węgry HA,HG|Ukraina UR-UZ,EM-EO|Białoruś EU-EW|Litwa LY|Łotwa YL|Estonia ES|Rosja UA-UI,R|Kaliningrad UA2,R2F,R2K|Azjatycka Rosja UA8-UA9,UA0,R8-R9,R0,RA8-RA9,RA0,RK8-RK9,RK0,RW8-RW9,RW0,RX8-RX9,RX0,RZ8-RZ9,RZ0,RV8-RV9,RV0,RU8-RU9,RU0,RT8-RT9,RT0
|Włochy I|Sardynia IS0,IM0|Francja F|Korsyka TK|Hiszpania EA-EH|Baleary EA6,EB6,EC6|Wyspy Kanaryjskie EA8,EB8,EC8|Portugalia CR-CT|Azory CU|Madera CT3,CT9,CR3|Anglia G,M,2E|Szkocja GM,MM,2M|Walia GW,MW,2W|Irlandia Północna GI,MI,2I|Wyspa Man GD,MD,2D|Jersey GJ,MJ,2J|Guernsey GU,MU,2U|Irlandia EI-EJ|Holandia PA-PI|Belgia ON-OT|Luksemburg LX|Szwajcaria HB|Liechtenstein HB0|Monako 3A|Andora C3|San Marino T7|Watykan HV|Malta 9H
|Dania OU-OZ,5P-5Q|Wyspy Owcze OY|Grenlandia OX|Norwegia LA-LN|Svalbard JW|Szwecja SA-SM,7S,8S|Finlandia OF-OJ|Wyspy Alandzkie OH0|Islandia TF|Słowenia S5|Chorwacja 9A|Bośnia i Hercegowina E7|Serbia YT-YU|Czarnogóra 4O|Macedonia Północna Z3|Kosowo Z6|Albania ZA|Grecja SV-SZ,J4|Kreta SV9,SW9|Rodos SV5,SW5|Bułgaria LZ|Rumunia YO-YR|Mołdawia ER|Turcja TA-TC,YM|Cypr 5B,C4,P3|Cypr (bazy brytyjskie) ZC4|Izrael 4X,4Z|Liban OD|Syria YK|Jordania JY|Irak YI|Iran EP-EQ|Kuwejt 9K|Arabia Saudyjska HZ,7Z,8Z|Katar A7|Bahrajn A9|Zjednoczone Emiraty Arabskie A6|Oman A4|Gruzja 4L|Armenia EK|Azerbejdżan 4J-4K|Kazachstan UN-UQ|Uzbekistan UJ-UM|Kirgistan EX|Tadżykistan EY|Turkmenistan EZ
|Indie VU|Pakistan AP|Sri Lanka 4S|Bangladesz S2|Nepal 9N|Mongolia JT-JV|Chiny B|Tajwan BU-BX|Hongkong VR|Japonia JA-JS,7J-7N,8J|Korea Południowa HL,DS-DT,6K-6N|Tajlandia HS,E2|Wietnam 3W,XV|Malezja 9M|Singapur 9V|Indonezja YB-YH|Filipiny DU-DZ,4D-4I|Australia VK|Nowa Zelandia ZL|Hawaje KH6,WH6,AH6,NH6|Guam KH2
|Maroko CN|Algieria 7X|Tunezja 3V|Libia 5A|Egipt SU|Republika Południowej Afryki ZR-ZU|Namibia V5|Botswana A2|Zambia 9J|Zimbabwe Z2|Mozambik C9|Angola D2|Kenia 5Z|Tanzania 5H|Uganda 5X|Etiopia ET|Nigeria 5N|Ghana 9G|Senegal 6W|Gambia C5|Mauretania 5T|Republika Zielonego Przylądka D4|Madagaskar 5R|Mauritius 3B8|Reunion FR|Rwanda 9X
|USA K,W,N,AA-AK|Alaska KL,AL,NL,WL|Portoryko KP3-KP4,NP3-NP4,WP3-WP4|Wyspy Dziewicze (USA) KP2,NP2,WP2|Kanada VA-VG,VO,VY|Meksyk XA-XI,4A-4C|Kuba CL-CM,CO,T4|Jamajka 6Y|Dominikana HI|Haiti HH|Bahamy C6|Barbados 8P|Trynidad i Tobago 9Y-9Z|Martynika FM|Gwadelupa FG|Gujana Francuska FY|Aruba P4|Curaçao PJ2|Bonaire PJ4|Bermudy VP9|Kostaryka TI|Panama HO-HP|Gwatemala TG|Honduras HQ-HR|Salwador YS|Nikaragua YN|Belize V3
|Kolumbia HJ-HK|Wenezuela YV-YY|Ekwador HC-HD|Peru OA-OC|Boliwia CP|Brazylia PP-PY,ZV-ZZ|Paragwaj ZP|Urugwaj CV-CX|Argentyna LO-LW,AY-AZ|Chile CA-CE,XQ-XR|Surinam PZ|Gujana 8R|Falklandy VP8`.replace(/\n/g, "").split("|").flatMap((q) => {
  const at = q.lastIndexOf(" "), A = "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ";
  return q.slice(at + 1).split(",").flatMap((r) => {
    const [a, b] = r.split("-");
    if (!b) return [[a, q.slice(0, at)]];
    return [...A.slice(A.indexOf(a.at(-1)), A.indexOf(b.at(-1)) + 1)].map((c) => [a.slice(0, -1) + c, q.slice(0, at)]);
  });
}).reduce((m, [k, v]) => m.set(k, v), new Map());
function countryOf(call) {
  // What stands before the stroke counts: SP6ABC/P is at home, EA8/DL1ABC is on the Canary Islands.
  const p = call.replace(/[<>]/g, "").split("/"), base = p[0];
  for (let n = 4; n; n--) { const c = PREFIXES.get(base.slice(0, n)); if (c && base.length >= n) return c; }
  return "";
}
