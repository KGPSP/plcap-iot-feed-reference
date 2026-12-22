#!/usr/bin/env python3
"""Odbiór z alarm.gov.pl przez obie implementacje. Tylko GET, bez sterowania sprzętem."""
import json
import subprocess
import sys
import tempfile
import time
from datetime import datetime, timezone
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
PROGRAMY = {
    "Python": (ROOT / "odbiornik", [sys.executable, str(ROOT / "odbiornik/odbiornik_iot_feed.py")]),
    "C": (ROOT / "odbiornik-c", [str(ROOT / "odbiornik-c/odbiornik-iot-feed")]),
}
PROFILE = {"0.1": "2026.1", "0.2": "2026.2"}


def przygotuj(katalog, jezyk, profil):
    zrodlo, program = PROGRAMY[jezyk]
    przyklad = zrodlo / "konfiguracja.przyklad.json"
    cfg = json.loads(przyklad.read_text(encoding="utf-8"))
    if (cfg["serwer"] != "https://alarm.gov.pl" or cfg["srodowisko"] != "production"
            or cfg["tryb"] != "obserwacja" or cfg["wyjscie"] != {"typ": "symulacja"}
            or cfg.get("dopusc_http_lokalny") or cfg["profil_iot"] != "0.1"):
        raise ValueError(f"{przyklad} nie odpowiada konfiguracji do obserwacji produkcji")
    for klucz in cfg["klucze"]:
        klucz["plik_pem"] = str(zrodlo / klucz["plik_pem"])
    folder = katalog / f"{jezyk}-{profil}"
    folder.mkdir()
    plik = folder / "konfiguracja.json"
    stan = folder / "stan.json"
    cfg.update(profil_iot=profil, plik_stanu=str(stan))
    plik.write_text(json.dumps(cfg), encoding="utf-8")
    return program, plik, stan


def odczytaj(program, plik, *argumenty):
    subprocess.run(program + ["--debug", *argumenty, "-k", str(plik)], check=True, timeout=60)


def sprawdz_stan(plik, profil):
    stan = json.loads(plik.read_text(encoding="utf-8"))
    if stan["serwer"] != "https://alarm.gov.pl" or stan["strumien"] != f"production|{profil}|{PROFILE[profil]}":
        raise ValueError(f"{plik}: niezgodny strumień")
    if not stan["ostatni_etag"] or stan["ostatnia_sekwencja"] <= 0:
        raise ValueError(f"{plik}: brak ETag lub sekwencji")
    if datetime.fromisoformat(stan["feed_wygasa"].replace("Z", "+00:00")) <= datetime.now(timezone.utc):
        raise ValueError(f"{plik}: kopia wygasła")
    return stan["ostatnia_sekwencja"], stan["ostatni_etag"]


def main():
    if not Path(PROGRAMY["C"][1][0]).is_file():
        raise ValueError("Najpierw wykonaj make -C odbiornik-c")
    with tempfile.TemporaryDirectory(prefix="plcap-obserwacja-") as tmp:
        proby = []
        for profil in PROFILE:
            for jezyk in PROGRAMY:
                print(f"\n--- {jezyk}, profil {profil}, obserwacja ---", flush=True)
                program, cfg, stan = przygotuj(Path(tmp), jezyk, profil)
                odczytaj(program, cfg, "sprawdz")
                odczytaj(program, cfg, "inicjalizuj")
                proby.append((jezyk, profil, program, cfg, stan, sprawdz_stan(stan, profil)))
        print("\nKolejny odczyt po 30 s. Każdy klient otworzy swój zapisany stan.", flush=True)
        time.sleep(30)
        for jezyk, profil, program, cfg, stan, (seq, etag) in proby:
            odczytaj(program, cfg, "uruchom", "--raz")
            nowa, nowy_etag = sprawdz_stan(stan, profil)
            if nowa <= seq or nowy_etag == etag:
                raise ValueError(f"{jezyk} {profil}: nie potwierdzono nowszej kopii po 30 s")
            print(f"[ OK ] {jezyk} {profil}, sekwencja {seq} → {nowa}, nowy ETag", flush=True)
    print("Zaliczono cztery próby odczytu. Wyjścia były wyłączone. Usunięto tymczasowe stany.")


if __name__ == "__main__":
    try:
        main()
    except (OSError, ValueError, KeyError, subprocess.SubprocessError) as blad:
        sys.exit(f"[BŁĄD] {blad}")
