"""python3 test_text.py: tidying up of what Whisper writes."""
import text as T
bad = 0
RAIL = "Rozmowa przez radio kolejowe. Dyżurny ruchu, mechanik, manewry, drogowcy, semafor, wjazdowy, wyjazdowy, tor pierwszy, tor drugi. Odbiór."
for raw, prompt, want in [
    ("Dziękuje za oglądanie. Dziękuje za oglądanie.", "", ""), ("[MUZYKA]", "", ""), ("*śmiech* *śmiech*", "", ""), ("- Dziękuję.", "", ""), ("... ... ...", "", ""),
    ("Dobry wieczór. Raz. Raz. Raz. Raz.", "", "Dobry wieczór. Raz."), ("Hello. Hello. Hello. Hello.", "", ""),
    ("Zapiszmy, że tak ma być, że tak ma być, że tak ma być, że tak ma być.", "", "Zapiszmy, że tak ma być."),
    ("Mechanik, proszę zatrzymać się przed tarczą i czekać.", RAIL, "Mechanik, proszę zatrzymać się przed tarczą i czekać."),
    ("- Tak, próba numer cztery pięć. - Tak.", RAIL, "Tak, próba numer cztery pięć. Tak."),
    ("Dyżurny ruchu, mechanik, manewry, drogowcy, semafor.", RAIL, ""),
    ("1, 2, 3, odbiór próbny.", RAIL, "1, 2, 3, odbiór próbny."),
    ("Tu 1-2-3-4-5, próba radia.", "", "Tu 1-2-3-4-5, próba radia."),
    ("Plan 1-2-3-4-50 do Testowa, boczny 99.", RAIL, "Plan 1-2-3-4-50 do Testowa, boczny 99."),
]:
    got = T.tidy(raw, prompt); bad += got != want
    print("OK  " if got == want else "BLAD", repr(got), "" if got == want else "zamiast " + repr(want))
raise SystemExit(bool(bad))
